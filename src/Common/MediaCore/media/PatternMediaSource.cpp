// ============================================================================
//  PatternMediaSource 实现 —— 内置测试图程序化渲染（两端同源，无文件 IO）
//
//  渲染底座：纯软件逐像素填充（无 GL / 无 Qt / 无平台 API），与 TextRasterizer
//  同纪律——editor 预览与 display 输出走同一实现，同一载荷逐位一致。
//  帧计数图案的文字经 TextRasterizer（两端同源光栅化，无字体时降级占位框）。
// ============================================================================

#include "media/PatternMediaSource.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "media/TextRasterizer.hpp"

namespace ms {

namespace {

// ---- 渲染小工具（行主序 RGBA，无填充行；两端同源：本文件唯一实现）---------

struct Rgba {
    std::uint8_t r, g, b, a;
};

/// 矩形填充（内部裁剪到帧边界）
void fillRect(PatternMediaSource::Frame& f, int x, int y, int w, int h,
              Rgba c) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(f.w, x + w);
    const int y1 = std::min(f.h, y + h);
    if (x0 >= x1 || y0 >= y1) return;
    const std::size_t row = static_cast<std::size_t>(f.w) * 4;
    for (int yy = y0; yy < y1; ++yy) {
        auto* p = f.rgba.data() + static_cast<std::size_t>(yy) * row +
                  static_cast<std::size_t>(x0) * 4;
        for (int xx = x0; xx < x1; ++xx, p += 4) {
            p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = c.a;
        }
    }
}

/// 文本帧 src-over 合成到画布中央（TextRasterizer 输出带 alpha 的 RGBA）
void blendCenter(PatternMediaSource::Frame& f,
                 const std::vector<std::uint8_t>& txt, int tw, int th) {
    if (tw <= 0 || th <= 0 || tw > f.w || th > f.h) return;
    const int ox = (f.w - tw) / 2;
    const int oy = (f.h - th) / 2;
    const std::size_t drow = static_cast<std::size_t>(f.w) * 4;
    for (int y = 0; y < th; ++y) {
        const auto* s = txt.data() + static_cast<std::size_t>(y) * tw * 4;
        auto* d = f.rgba.data() + static_cast<std::size_t>(oy + y) * drow +
                  static_cast<std::size_t>(ox) * 4;
        for (int x = 0; x < tw; ++x, s += 4, d += 4) {
            const std::uint32_t a = s[3]; // 0..255
            if (a == 0) continue;
            if (a >= 255) {
                d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
            } else {
                // src-over（画布底恒不透明）
                d[0] = static_cast<std::uint8_t>(
                    (s[0] * a + d[0] * (255 - a)) / 255);
                d[1] = static_cast<std::uint8_t>(
                    (s[1] * a + d[1] * (255 - a)) / 255);
                d[2] = static_cast<std::uint8_t>(
                    (s[2] * a + d[2] * (255 - a)) / 255);
                d[3] = 255;
            }
        }
    }
}

/// 图案名 → 枚举（宽容解析：未知值落回 SMPTE，与 live_ingest 同纪律）
PatternMediaSource::PatternId parsePatternName(const std::string& raw) {
    std::string n;
    n.reserve(raw.size());
    for (char c : raw)
        n.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    if (n.empty() || n == "smpte")     return PatternMediaSource::PatternId::Smpte;
    if (n == "gray")                   return PatternMediaSource::PatternId::Gray;
    if (n == "grid")                   return PatternMediaSource::PatternId::Grid;
    if (n == "checker")                return PatternMediaSource::PatternId::Checker;
    if (n == "scroll")                 return PatternMediaSource::PatternId::Scroll;
    if (n == "framecount")             return PatternMediaSource::PatternId::FrameCount;
    return PatternMediaSource::PatternId::Smpte; // 未知名宽容回退（默认彩条）
}

} // namespace

// ---------------------------------------------------------------------------
// prepare：PatternPayload → 解析 + 初始帧（无文件 IO）
// ---------------------------------------------------------------------------
bool PatternMediaSource::prepare(const Asset& asset) {
    if (asset.kind != AssetKind::TestPattern) return false; // 装配错位防御
    return prepareFrame(asset);
}

bool PatternMediaSource::prepareFrame(const Asset& asset) {
    pattern_  = parsePatternName(asset.pattern_name);
    speed_    = asset.pattern_speed > 0.0 ? asset.pattern_speed : 1.0;
    animated_ =
        (pattern_ == PatternId::Scroll || pattern_ == PatternId::FrameCount);

    auto f = std::make_shared<Frame>();
    // 帧尺寸 = asset.width/height（编辑器建素材定）；非法值回退 1080p
    f->w = std::clamp(asset.width  > 0 ? asset.width  : 1920, 64, 3840);
    f->h = std::clamp(asset.height > 0 ? asset.height : 1080, 64, 3840);
    f->rgba.assign(static_cast<std::size_t>(f->w) * f->h * 4, 0);

    last_phase_us_ = 0;
    renderFrame(pattern_, 0, f); // 初始帧（动态图案 = 相位 0，首帧即有画面）
    publish(std::move(f));
    return true;
}

bool PatternMediaSource::produce(std::int64_t media_us) {
    if (!animated_) {
        // 静态图案：prepare 期已就绪，任意时刻恒命中（Text 单帧同语义）
        std::lock_guard<std::mutex> lock(publish_mutex_);
        return published_ != nullptr;
    }
    if (media_us < 0) media_us = 0;
    // 同相位去重：调度器对同帧重复 produce 不重绘
    if (media_us == last_phase_us_) return true;
    last_phase_us_ = media_us;

    auto f = std::make_shared<Frame>();
    {
        std::lock_guard<std::mutex> lock(publish_mutex_);
        if (!published_) return false; // release 后无帧（尺寸沿用已发布帧）
        f->w = published_->w;
        f->h = published_->h;
    }
    f->rgba.assign(static_cast<std::size_t>(f->w) * f->h * 4, 0);
    renderFrame(pattern_, media_us, f);
    publish(std::move(f));
    return true;
}

bool PatternMediaSource::frameView(FrameView& out) const {
    std::shared_ptr<const Frame> snap;
    {
        std::lock_guard<std::mutex> lock(publish_mutex_);
        snap = published_;
    }
    if (!snap || snap->w <= 0 || snap->h <= 0 || snap->rgba.empty())
        return false;
    out.width  = snap->w;
    out.height = snap->h;
    out.stride = static_cast<std::uint32_t>(snap->w) * 4;
    out.rgba   = snap->rgba.data();
    out.keep   = snap; // 快照保活：draw 期间解码线程发布新帧不悬垂
    out.domain = FrameDomain::CpuRgba;
    out.native = nullptr;
    out.pts_us = 0;    // 无时间轴源恒 0（未来帧拒绝豁免，FrameView 契约）
    return true;
}

void PatternMediaSource::release() {
    std::lock_guard<std::mutex> lock(publish_mutex_);
    published_.reset();
    last_phase_us_ = -1;
}

void PatternMediaSource::publish(std::shared_ptr<const Frame>&& f) {
    std::lock_guard<std::mutex> lock(publish_mutex_);
    published_ = std::move(f);
}

// ---------------------------------------------------------------------------
// renderFrame：图案分派（phase_us = media_us，动画相位源）
// ---------------------------------------------------------------------------
bool PatternMediaSource::renderFrame(PatternId id, std::int64_t phase_us,
                                     std::shared_ptr<Frame>& out) const {
    Frame& f = *out;
    switch (id) {
        case PatternId::Smpte:      drawSmpte(f);                    break;
        case PatternId::Gray:       drawGray(f);                     break;
        case PatternId::Grid:       drawGrid(f);                     break;
        case PatternId::Checker:    drawChecker(f);                  break;
        case PatternId::Scroll:     drawScroll(f, phase_us, speed_); break;
        case PatternId::FrameCount: drawFrameCount(f, phase_us);     break;
    }
    return true;
}

// ---------------------------------------------------------------------------
// SMPTE 彩条（75% 幅度 EG 1-1990 近似布局）：
//   上 2/3 高：7 等宽竖条（白黄青绿品红红蓝）
//   中 1/12：  蓝黑品红黑青黑灰（与上带 7 条对齐）
//   底 1/4：   -I 深蓝 / 75% 白 / +Q 紫 / 黑，右 1/4 内 PLUGE 微差黑条
// ---------------------------------------------------------------------------
void PatternMediaSource::drawSmpte(Frame& f) {
    static const Rgba bars[7] = {
        {191, 191, 191, 255}, {191, 191, 0, 255}, {0, 191, 191, 255},
        {0, 191, 0, 255},     {191, 0, 191, 255}, {191, 0, 0, 255},
        {0, 0, 191, 255},
    };
    static const Rgba mid[7] = {
        {0, 0, 191, 255},   {19, 19, 19, 255},  {191, 0, 191, 255},
        {19, 19, 19, 255},  {0, 191, 191, 255}, {19, 19, 19, 255},
        {191, 191, 191, 255},
    };
    const int w = f.w, h = f.h;
    const int top_h = h * 2 / 3;  // 上带 2/3
    const int mid_h = h / 12;     // 中带 1/12
    const int bot_y = top_h + mid_h;
    const int bot_h = h - bot_y;  // 底带余量（吸收整除残差）

    for (int i = 0; i < 7; ++i) {
        const int x0 = i * w / 7;
        const int x1 = (i + 1) * w / 7;
        fillRect(f, x0, 0, x1 - x0, top_h, bars[i]);          // 上带
        fillRect(f, x0, top_h, x1 - x0, mid_h, mid[i]);       // 中带
    }
    // 底带左 3/4：-I 深蓝 / 白 / +Q 紫 / 黑（四等分）
    fillRect(f, 0,          bot_y, w / 4, bot_h, {0, 33, 89, 255});
    fillRect(f, w / 4,      bot_y, w / 4, bot_h, {191, 191, 191, 255});
    fillRect(f, w / 2,      bot_y, w / 4, bot_h, {50, 0, 106, 255});
    fillRect(f, 3 * w / 4,  bot_y, w - 3 * w / 4, bot_h, {19, 19, 19, 255});
    // PLUGE 微差黑（底带右 1/4 内三竖条：-4% / 0 / +4 IRE）
    const int pw   = w / 12;
    const int px   = 3 * w / 4;
    fillRect(f, px,          bot_y, pw, bot_h, {9, 9, 9, 255});
    fillRect(f, 3 * w / 4 + pw,     bot_y, pw, bot_h, {41, 41, 41, 255});
    // 第三段保持底色 19（0 IRE 基准黑）
}

// ---------------------------------------------------------------------------
// 灰阶条：16 竖条线性 0→255
// ---------------------------------------------------------------------------
void PatternMediaSource::drawGray(Frame& f) {
    const int n = 16;
    for (int i = 0; i < n; ++i) {
        const int v =
            static_cast<int>(std::lround(i * 255.0 / (n - 1)));
        fillRect(f, i * f.w / n, 0, (i + 1) * f.w / n - i * f.w / n, f.h,
                 Rgba{static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v),
                      static_cast<std::uint8_t>(v), 255});
    }
}

// ---------------------------------------------------------------------------
// 网格准星：30% 灰底 + 10x10 白网格 + 中央加粗十字 + 圆圈 + 边框
// ---------------------------------------------------------------------------
void PatternMediaSource::drawGrid(Frame& f) {
    const int w = f.w, h = f.h;
    fillRect(f, 0, 0, w, h, {32, 32, 32, 255}); // 底色
    const int lw = std::max(1, std::min(w, h) / 480); // 线宽（随分辨率缩放）
    const int cells = 10;
    // 10 等分网格（白线）
    for (int i = 1; i < cells; ++i) {
        const int x = i * w / cells;
        const int y = i * h / cells;
        fillRect(f, x - lw / 2, 0, lw, h, {255, 255, 255, 255});
        fillRect(f, 0, y - lw / 2, w, lw, {255, 255, 255, 255});
    }
    // 中线加粗（2 倍宽）
    fillRect(f, w / 2 - lw, 0, lw * 2, h, {255, 255, 255, 255});
    fillRect(f, 0, h / 2 - lw, w, lw * 2, {255, 255, 255, 255});
    // 中心圆圈（半径 = 短边 1/8；Bresenham 近似：双循环描点）
    {
        const int cx = w / 2, cy = h / 2;
        const int r = std::min(w, h) / 6;
        const int r2 = r * r;
        for (int dy = -r; dy <= r; ++dy) {
            const int y = cy + dy;
            if (y < 0 || y >= h) continue;
            const int dx = static_cast<int>(std::sqrt(static_cast<double>(r2 - dy * dy)));
            auto* row = f.rgba.data() + static_cast<std::size_t>(y) * f.w * 4;
            for (int s = -1; s <= 1; s += 2) {
                const int px = cx + s * dx;
                if (px < 0 || px >= f.w) continue;
                row[static_cast<std::size_t>(px) * 4 + 0] = 255;
                row[static_cast<std::size_t>(px) * 4 + 1] = 255;
                row[static_cast<std::size_t>(px) * 4 + 2] = 255;
                row[static_cast<std::size_t>(px) * 4 + 3] = 255;
            }
        }
    }
    // 边框
    fillRect(f, 0, 0, f.w, lw, {255, 255, 255, 255});
    fillRect(f, 0, f.h - lw, f.w, lw, {255, 255, 255, 255});
    fillRect(f, 0, 0, lw, f.h, {255, 255, 255, 255});
    fillRect(f, f.w - lw, 0, lw, f.h, {255, 255, 255, 255});
}

// ---------------------------------------------------------------------------
// 棋盘格：8x8 黑白交替 + 2px 灰边框（对齐参照）
// ---------------------------------------------------------------------------
void PatternMediaSource::drawChecker(Frame& f) {
    const int cells = 8;
    const int cw = std::max(1, f.w / cells);
    const int ch = std::max(1, f.h / cells);
    for (int r = 0; r < cells; ++r)
        for (int c = 0; c < cells; ++c) {
            const bool white = ((r + c) & 1) == 0;
            fillRect(f, r * cw, c * ch, cw, ch,
                     white ? Rgba{255, 255, 255, 255} : Rgba{0, 0, 0, 255});
        }
    // 边框（检查格子数与帧尺寸的整除残差）
    fillRect(f, 0, 0, f.w, 2, {128, 128, 128, 255});
    fillRect(f, 0, f.h - 2, f.w, 2, {128, 128, 128, 255});
    fillRect(f, 0, 0, 2, f.h, {128, 128, 128, 255});
    fillRect(f, f.w - 2, 0, 2, f.h, {128, 128, 128, 255});
}

// ---------------------------------------------------------------------------
// 滚动条纹（动态）：竖条纹水平循环滚动，speed 倍率；每周期前 3 条着
// 红绿蓝（肉眼直读滚动方向与延迟），其余黑白交替
// ---------------------------------------------------------------------------
void PatternMediaSource::drawScroll(Frame& f, std::int64_t phase_us,
                                    double speed) {
    const int bar_w = std::max(8, f.h / 12);       // 条宽随帧高缩放
    const int period = bar_w * 8;                  // 8 条一周期
    // 1 倍速 = 每秒滚 1/4 屏（1080p ≈ 270 px/s，肉眼舒适）
    const double px_per_sec = f.h / 4.0 * (speed > 0.0 ? speed : 1.0);
    const long long off = static_cast<long long>(
        std::llround(phase_us / 1e6 * px_per_sec)) % period;

    fillRect(f, 0, 0, f.w, f.h, {0, 0, 0, 255}); // 黑底
    // 条纹沿"图案坐标"整体右移 off：第 j 条左边缘 = j*bar_w + off（可负），
    // 颜色由周期内索引 k = j mod 8 决定（颜色随条纹平移——滚动语义正确）
    for (long long j = -(off / bar_w) - 1;
         j * bar_w + static_cast<long long>(off) < f.w; ++j) {
        const long long k = ((j % 8) + 8) % 8; // 周期内索引：0=红 1=绿 2=蓝
        Rgba c = (k == 0)   ? Rgba{255, 0, 0, 255}
                 : (k == 1) ? Rgba{0, 255, 0, 255}
                 : (k == 2) ? Rgba{0, 0, 255, 255}
                            : ((k % 2 == 0) ? Rgba{255, 255, 255, 255}
                                            : Rgba{0, 0, 0, 255});
        fillRect(f, static_cast<int>(j * bar_w + off), 0, bar_w, f.h, c);
    }
}

// ---------------------------------------------------------------------------
// 帧计数（动态）：黑底中央白字 "Frame N" + "MM:SS.mmm"（25fps 假定帧号；
// TextRasterizer 两端同源光栅化 + src-over 合成）
// ---------------------------------------------------------------------------
void PatternMediaSource::drawFrameCount(Frame& f, std::int64_t phase_us) {
    fillRect(f, 0, 0, f.w, f.h, {0, 0, 0, 255});
    const long long frame_no = phase_us / 40000; // 25 fps 基准
    const long long ms = phase_us / 1000;
    char buf[96];
    std::snprintf(buf, sizeof(buf), "Frame %lld\n%02lld:%02lld.%03lld",
                  frame_no, ms / 60000, (ms / 1000) % 60, ms % 1000);

    TextStyle st; // ms::TextStyle（TextRasterizer.hpp 同 namespace 定义）
    st.content  = buf;    st.font_size = std::clamp(f.h / 10, 24, 128);
    st.color    = 0xFFFFFF;
    st.h_align  = 1;
    std::vector<std::uint8_t> txt;
    int tw = 0, th = 0;
    if (TextRasterizer::render(st, txt, tw, th)) {
        blendCenter(f, txt, tw, th);
    } else {
        // 无可用字体：占位 = 中央白块闪现（1Hz 翻转，仍可测延迟）
        const int bw = f.w / 8, bh = f.h / 4;
        const bool on = (phase_us / 500000) % 2 == 0;
        if (on) fillRect(f, f.w / 2 - bw / 2, f.h / 2 - bh / 2, bw, bh,
                         {255, 255, 255, 255});
    }
}

} // namespace ms
