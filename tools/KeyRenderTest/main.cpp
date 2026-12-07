// ============================================================================
//  KeyRenderTest —— 抠像（key → alpha）软渲染验证（2026-12-06）
//
//  直接驱动 SoftRenderer::draw()（轴对齐路径），逐用例断言六项判据：
//    T1 选择性全透      T2 白保留全不透    T3 羽化带线性 alpha
//    T4 色度亮度无关    T5 色度近黑地板    T6 关闭逐位直通
//    T7 遮罩预览        T8 溢色抑制（向亮度收敛→灰）
//  编译（cl 直编，见 memory 编译环境）：
//    cl /std:c++17 /EHsc /utf-8 /I <MC> main.cpp <MC>\engine\SoftRenderer.cpp
// ============================================================================

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "engine/SoftRenderer.hpp"

using ms::DrawItem;
using ms::FrameView;
using ms::SoftRenderer;

namespace {

int g_fail = 0;

/// RGBA 打包 → "r,g,b,a" 便于失败信息
void expect(const char* name, std::uint32_t got, std::uint32_t want_rgb,
            int a_lo, int a_hi) {
    const int r = static_cast<int>(got >> 24 & 0xFF);
    const int g = static_cast<int>(got >> 16 & 0xFF);
    const int b = static_cast<int>(got >> 8  & 0xFF);
    const int a = static_cast<int>(got       & 0xFF);
    const int wr = static_cast<int>(want_rgb >> 16 & 0xFF);
    const int wg = static_cast<int>(want_rgb >> 8  & 0xFF);
    const int wb = static_cast<int>(want_rgb       & 0xFF);
    const bool ok = std::abs(r - wr) <= 2 && std::abs(g - wg) <= 2 &&
                    std::abs(b - wb) <= 2 && a >= a_lo && a <= a_hi;
    std::printf("%-28s %s   got=(%d,%d,%d,%d) want=(%d,%d,%d,%d..%d)\n",
                name, ok ? "[PASS]" : "[FAIL]", r, g, b, a, wr, wg, wb, a_lo, a_hi);
    if (!ok) ++g_fail;
}

/// 构造 w×h 纯色不透明帧
FrameView solidFrame(std::vector<std::uint8_t>& buf, int w, int h,
                     std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    buf.assign(static_cast<std::size_t>(w) * h * 4, 0);
    for (std::size_t i = 0; i < buf.size(); i += 4) {
        buf[i + 0] = r; buf[i + 1] = g; buf[i + 2] = b; buf[i + 3] = 255;
    }
    FrameView f;
    f.width = w; f.height = h; f.stride = static_cast<std::uint32_t>(w * 4);
    f.rgba = buf.data(); f.domain = ms::FrameDomain::CpuRgba;
    return f;
}

/// 画布中心单像素 draw
std::uint32_t drawOne(SoftRenderer& sr, const FrameView& f, DrawItem di) {
    di.x = 0; di.y = 0; di.w = f.width; di.h = f.height; // 1:1 全幅
    di.opacity = 1.0;
    sr.draw(di, f);
    return sr.pixel(0, 0);
}

/// 基础 DrawItem（key 参数外部填）
DrawItem baseDi() {
    DrawItem di;
    di.crop_u0 = 0.0; di.crop_v0 = 0.0; di.crop_u1 = 1.0; di.crop_v1 = 1.0;
    return di;
}

} // namespace

int main() {
    constexpr int W = 8, H = 8;
    DrawItem di;
    std::vector<std::uint8_t> buf;

    // ---- T1 选择性（mode=1）绿幕全透：dist=0 ≤ min → 画布保持清屏黑 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 1; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        const auto f = solidFrame(buf, W, H, 0, 255, 0);
        expect("T1 selective green->hole", drawOne(sr, f, di), 0x000000, 255, 255);
    }
    // ---- T2 选择性白保留：dist=1/√3≈0.577 ≥ max → 全不透 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 1; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        const auto f = solidFrame(buf, W, H, 255, 255, 255);
        expect("T2 selective white->keep", drawOne(sr, f, di), 0xFFFFFF, 255, 255);
    }
    // ---- T3 羽化带线性：(0,255,199) → dist=(199/255)/√3≈0.4508 →
    //      kf=(0.4508-0.4)/0.1≈0.508 → 混黑底 g≈129 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 1; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        const auto f = solidFrame(buf, W, H, 0, 255, 199);
        // 黑底 over 合成：rgb=src×kf（g=255×0.508≈129、b=199×0.508≈101），
        // alpha=src_a+dst_a×(1-kf)=255（背景不透明，over 算子恒 255）
        expect("T3 feather band alpha", drawOne(sr, f, di), 0x008165, 255, 255);
    }
    // ---- T4 色度亮度无关：暗绿 (0,64,0) 与亮绿 (0,255,0) 同为全透 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 2; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        const auto fdark = solidFrame(buf, W, H, 0, 64, 0);
        expect("T4a chroma dark green", drawOne(sr, fdark, di), 0x000000, 255, 255);
        SoftRenderer sr2; sr2.beginFrame(W, H);
        const auto fbright = solidFrame(buf, W, H, 0, 255, 0);
        expect("T4b chroma bright green", drawOne(sr2, fbright, di), 0x000000, 255, 255);
    }
    // ---- T5 色度近黑地板：(10,10,10) 无色度意义 → 判远 → 全不透 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 2; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        const auto f = solidFrame(buf, W, H, 10, 10, 10);
        expect("T5 chroma near-black keep", drawOne(sr, f, di), 0x0A0A0A, 255, 255);
    }
    // ---- T6 关闭（mode=0）直通：绿帧逐位落画布 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 0;
        const auto f = solidFrame(buf, W, H, 0, 255, 0);
        expect("T6 off passthrough", drawOne(sr, f, di), 0x00FF00, 255, 255);
    }
    // ---- T7 遮罩预览：羽化色 + view_mask → rgb=白、alpha=kf≈129 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 1; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        di.key_view_mask = true;
        const auto f = solidFrame(buf, W, H, 0, 255, 199);
        // 白×kf=129 混黑底 → (129,129,129)：遮罩形状灰阶一目了然
        expect("T7 view mask white", drawOne(sr, f, di), 0x818181, 255, 255);
    }
    // ---- T8 溢色抑制：淡绿 (100,255,100) + spill → 向亮度收敛≈(191,191,191) ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 2; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        di.key_spill = true;
        const auto f = solidFrame(buf, W, H, 100, 255, 100);
        expect("T8 spill to luminance", drawOne(sr, f, di), 0xBFBFBF, 250, 255);
    }
    // ---- T9 反选（invert，2026-12-06）：选区翻转——绿（选区内）保留
    //      全不透、白（选区外）抠除透底。kf → 1-kf 羽化带同步反向 ----
    {
        SoftRenderer sr; sr.beginFrame(W, H);
        di = baseDi();
        di.key_mode = 1; di.key_color[0] = 0; di.key_color[1] = 1; di.key_color[2] = 0;
        di.key_invert = true;
        const auto fgreen = solidFrame(buf, W, H, 0, 255, 0);
        expect("T9a invert green->keep", drawOne(sr, fgreen, di), 0x00FF00, 255, 255);
        SoftRenderer sr2; sr2.beginFrame(W, H);
        const auto fwhite = solidFrame(buf, W, H, 255, 255, 255);
        expect("T9b invert white->hole", drawOne(sr2, fwhite, di), 0x000000, 255, 255);
    }

    if (g_fail == 0) {
        std::printf("\nALL PASS\n");
    } else {
        std::printf("\nFAILED %d case(s)\n", g_fail);
    }
    return g_fail == 0 ? 0 : 1;
}
