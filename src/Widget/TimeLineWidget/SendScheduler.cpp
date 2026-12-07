// ============================================================================
//  SendScheduler.cpp —— 时敏指令发送调度线程实现
// ============================================================================
// 语义移植对照（旧实现 → 本线程，逐位同源）：
//   * Mapping 求值链：MappingClipModel::emitForFrame/evaluateAndSend/evalList
//    （9df35f3e 补帧迭代后版本）——区间 [st,en] 双闭、绝对帧号判等去重、
//     $percent/$frame 注入、with(Math) 求值、List/Int/Float/String 四态、
//     补帧代表时刻 = max(framesToUs(f), st)、出区间复位去重；
//   * Artnet 解码发送链：ArtnetClipModel::onPlayheadAdvanced/emitVideoFrame/
//     ensureVideoOpened/readFrameAt/extractDmx/sendFrames——区间 [st,en)
//     前闭后开、相对视频帧号去重、离开不清零（状态表保持末帧 50Hz 重发）、
//     FFV1 512×N 校验、GRAY8 直读 / RGBA 取 R、owner 桶状态表；
//   * 补帧 cap：Mapping 120 / Artnet 8（每帧 seek+decode 成本高）。
// 【2026-12-07 Curve 并入（曲线片段移植）】求值链与 Mapping 同构：区间
//   [st,en] 双闭、绝对帧号判等去重、$percent/$frame 注入、with(Math) 求值、
//   List/Int/Float/String 四态、补帧 cap 120、出区间复位去重；新增曲线
//   位置取值（弧长样本表二分插值，算法复刻 Clips/Curve/CurvePath.cpp——
//   主程序源不含插件目录源码铁律）与 $x/$y/$z 注入（节点侧 publishAt
//   同源）、表达式空 = List [x,y,z] 默认载荷。
// 差异点（治本带来的唯一行为变化）：
//   * 驱动源从"GUI 33ms tick 采样（适配器 onPlayheadAdvanced 虚钩子）"换成
//     "调度线程按主时钟帧格 deadline 醒"——发送不再受 GUI 事件循环抖动影响
//    （补帧从常态机制退化为时钟读数跳变时的兜底，如 seek/卡顿恢复）；
//   * seek poke 保留暂停态拖动求值（旧 updateControlTriggers 同语义）。
// ============================================================================

#include "SendScheduler.hpp"

#include <algorithm>
#include <chrono>
#include <cmath> // llround
#include <cstdio>
#include <cstdlib>
#include <cstring> // memcpy（extractDmx GRAY8 整行拷贝，审计 PERF-11）
#include <unordered_map>

#include <QDateTime>
#include <QElapsedTimer>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtMath> // M_PI/M_E（QJSEngine 全局常量，MappingClipModel 同源）

#include "Common/AppConfig/ConstantDefines.h"  // AppConstants::MEDIA_LIBRARY_STORAGE_DIR
#include "Common/AppConfig/OSCMessage.h"      // OSCMessage（parseOSC 载荷）
#include "Common/BaseClass/TimeLineDefines.h" // QtTimeline::usToFrames/framesToUs
#include "Common/Devices/ArtnetSender/ArtnetService.h"
#include "Common/Devices/ArtnetSender/ArtnetFrame.h"
#include "Common/Devices/StatusContainer/StatusContainer.h" // parseOSC 发送入口

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX // 防 min/max 宏污染 std::min/std::max（本项目约定，同全局先例）
#endif
#include <windows.h> // timeBeginPeriod/timeEndPeriod（winmm）
#pragma comment(lib, "winmm.lib")
#endif

namespace ms {

// ===========================================================================
// 诊断探针（MS_SCHED_DBG=1）：调度拍/补帧/采纳事件 stderr 限速打印
// ===========================================================================
namespace {
bool schedDbg() {
    static const bool on = std::getenv("MS_SCHED_DBG") != nullptr;
    return on;
}
} // namespace

// ===========================================================================
// Curve 弧长样本表（2026-12-07 曲线片段并入）：算法逐位同源复刻
// src/Clips/Curve/CurvePath.cpp（向心 Catmull-Rom kCentripetalAlpha=0.5 +
// 每段 kSteps=24 弧长取样 + positionAtFraction 二分插值）。主程序源不含
// 插件目录源码（2026-11-13 彻底解耦铁律），故本地复刻——**改动两侧须
// 同步**（原件为权威；数值语义：float 位置 + double 累积弧长）。
// ===========================================================================
namespace {

constexpr float kCurveCentripetalAlpha = 0.5f;
constexpr int   kCurveSteps            = 24;

using CurvePt = std::array<float, 3>;

float curveDist(const CurvePt& a, const CurvePt& b) {
    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// knotSpan：distance^alpha（下限 1e-4 防重合点零跨度——CurvePath 同源）
float curveKnotSpan(const CurvePt& a, const CurvePt& b) {
    return std::pow(std::max(curveDist(a, b), 1.0e-4f),
                    kCurveCentripetalAlpha);
}

// lerpKnot：结点区间线性插值（span≈0 → a——CurvePath 同源）
CurvePt curveLerpKnot(const CurvePt& a, const CurvePt& b, float ta, float tb,
                      float t) {
    const float span = tb - ta;
    if (std::abs(span) < 1.0e-6f) return a;
    const float w = (t - ta) / span;
    return {a[0] * (1.0f - w) + b[0] * w,
            a[1] * (1.0f - w) + b[1] * w,
            a[2] * (1.0f - w) + b[2] * w};
}

// centripetalPoint：段内 u ∈ [0,1] 三次插值（CurvePath::centripetalPoint 同构）
CurvePt curveCentripetalPoint(const CurvePt& p0, const CurvePt& p1,
                              const CurvePt& p2, const CurvePt& p3, float u) {
    const float t0 = 0.0f;
    const float t1 = t0 + curveKnotSpan(p0, p1);
    const float t2 = t1 + curveKnotSpan(p1, p2);
    const float t3 = t2 + curveKnotSpan(p2, p3);
    const float t  = t1 + (t2 - t1) * std::clamp(u, 0.0f, 1.0f);

    const CurvePt a1 = curveLerpKnot(p0, p1, t0, t1, t);
    const CurvePt a2 = curveLerpKnot(p1, p2, t1, t2, t);
    const CurvePt a3 = curveLerpKnot(p2, p3, t2, t3, t);
    const CurvePt b1 = curveLerpKnot(a1, a2, t0, t2, t);
    const CurvePt b2 = curveLerpKnot(a2, a3, t1, t3, t);
    return curveLerpKnot(b1, b2, t1, t2, t);
}

// 控制点环绕/clamp 取值（closed ∧ n≥3 环绕，否则 clamp 首尾——pointAt 同源）
CurvePt curvePointAt(const std::vector<CurvePt>& pts, bool closed, int index) {
    const int count = static_cast<int>(pts.size());
    if (count == 0) return {0.f, 0.f, 0.f};
    if (closed && count >= 3) {
        int wrapped = index % count;
        if (wrapped < 0) wrapped += count;
        return pts[static_cast<size_t>(wrapped)];
    }
    if (index < 0) return pts.front();
    if (index >= count) return pts.back();
    return pts[static_cast<size_t>(index)];
}

int curveSegmentCount(const std::vector<CurvePt>& pts, bool closed) {
    const int count = static_cast<int>(pts.size());
    if (closed && count >= 3) return count;
    return std::max(0, count - 1);
}

} // namespace

namespace {

/// 弧长样本表构建（CurvePath::rebuildSamples 逐位同源）：每段 25 个采样
///（跨段共享端点），累积弧长 double。输出与 CurveRun 的样本槽位对齐。
void buildCurveSamples(const std::vector<CurvePt>& pts, bool closed,
                       std::vector<CurvePt>& out_pos,
                       std::vector<double>& out_dist, double& out_length) {
    out_pos.clear();
    out_dist.clear();
    out_length = 0.0;
    const int segments = curveSegmentCount(pts, closed);
    if (pts.empty()) return;
    if (segments == 0) {
        out_pos.push_back(pts.front());
        out_dist.push_back(0.0);
        return;
    }
    bool has_previous = false;
    CurvePt previous{};
    for (int segment = 0; segment < segments; ++segment) {
        for (int step = 0; step <= kCurveSteps; ++step) {
            if (segment > 0 && step == 0) continue; // 跨段共享端点
            const CurvePt position = curveCentripetalPoint(
                curvePointAt(pts, closed, segment - 1),
                curvePointAt(pts, closed, segment),
                curvePointAt(pts, closed, segment + 1),
                curvePointAt(pts, closed, segment + 2),
                float(step) / float(kCurveSteps));
            if (has_previous) out_length += double(curveDist(previous, position));
            out_pos.push_back(position);
            out_dist.push_back(out_length);
            previous = position;
            has_previous = true;
        }
    }
}

/// fraction → 位置（CurvePath::positionAtFraction 逐位同源二分插值）。
/// 空样本表 = 原点（调用方保证 points 非空时样本表非空）。
std::array<double, 3> curvePositionAt(const std::vector<CurvePt>& pos,
                                      const std::vector<double>& dist,
                                      double arc_length, double fraction) {
    if (pos.empty()) return {0.0, 0.0, 0.0};
    if (pos.size() == 1 || arc_length <= 1.0e-8) {
        const CurvePt& p = pos.front();
        return {double(p[0]), double(p[1]), double(p[2])};
    }
    const double distance = std::clamp(fraction, 0.0, 1.0) * arc_length;
    if (distance <= 0.0) {
        const CurvePt& p = pos.front();
        return {double(p[0]), double(p[1]), double(p[2])};
    }
    if (distance >= arc_length) {
        const CurvePt& p = pos.back();
        return {double(p[0]), double(p[1]), double(p[2])};
    }
    int low = 0;
    int high = static_cast<int>(dist.size()) - 1;
    while (low < high) {
        const int mid = (low + high) / 2;
        if (dist[static_cast<size_t>(mid)] < distance) low = mid + 1;
        else high = mid;
    }
    if (low <= 0) {
        const CurvePt& p = pos.front();
        return {double(p[0]), double(p[1]), double(p[2])};
    }
    const size_t i = static_cast<size_t>(low);
    const size_t prev = i - 1;
    const double span = dist[i] - dist[prev];
    const float weight =
        span > 1.0e-8 ? float((distance - dist[prev]) / span) : 0.0f;
    const CurvePt& a = pos[prev];
    const CurvePt& b = pos[i];
    return {double(a[0] * (1.0f - weight) + b[0] * weight),
            double(a[1] * (1.0f - weight) + b[1] * weight),
            double(a[2] * (1.0f - weight) + b[2] * weight)};
}

/// 默认曲线（CurvePath::resetToDefault 同款 6 点——空 points 语义：
/// fromJson 空数组 → resetToDefault，与模型镜像/编辑区一致）
std::vector<CurvePt> defaultCurvePoints() {
    return {{0.0f, 0.0f, 0.0f},  {1.2f, 0.3f, 0.6f}, {1.8f, 1.5f, 1.5f},
            {0.4f, 2.5f, 0.7f},  {-1.0f, 1.8f, 1.6f}, {-1.3f, 0.4f, 0.4f}};
}

} // namespace

// ---------------------------------------------------------------------------
// 1D 函数曲线（Curve1D 专用，2026-12-07 三维分化）：单调三次插值
// （Fritsch–Carlson）逐位同源复刻 src/Nodes/CurvesNode/Core/Curve1DCore.cpp
//（节点体系权威版；Clips/Curve1D 插件持同源副本）。与参数化 Catmull-Rom
// 的本质差异：以 X 为参数轴（曲线即 y=f(progress)），关键点间严格单调、
// 不过冲、不回弯（Catmull-Rom 的 X 分量在长短段相邻时会过冲回弯成"钩子"，
// 不适合包络）。端点外 hold 端值。主程序禁含插件/节点目录源码（铁律），
// 故本地复刻——**改动两侧须同步**（哨兵 tools/audit/check_curve_copies.py
// 锚定特征；数值语义：float 控制点 → double 求值）。
// ---------------------------------------------------------------------------
namespace {

/// 单调三次插值切线表（Curve1DCore::buildMonoCurve 逐位同源）。
/// 输入点按 X 升序重排（normalizeCurve1D 语义兜底——X 重合段记 0 斜率）。
void buildCurveMono(std::vector<CurvePt> points,
                    PlaybackSendScheduler::CurveMono& out) {
    std::sort(points.begin(), points.end(),
              [](const CurvePt& a, const CurvePt& b) { return a[0] < b[0]; });
    const int n = static_cast<int>(points.size());
    out.xs.clear(); out.ys.clear(); out.ms.clear();
    if (n == 0) return;
    out.xs.reserve(n); out.ys.reserve(n); out.ms.resize(n);
    for (const CurvePt& p : points) {
        out.xs.push_back(double(p[0]));
        out.ys.push_back(double(p[1]));
    }
    if (n == 1) { out.ms.push_back(0.0); return; }
    // 各段平均斜率（X 重合段记 0 → 垂直跳变）
    std::vector<double> delta(static_cast<size_t>(std::max(1, n - 1)), 0.0);
    for (int i = 0; i + 1 < n; ++i) {
        const double h = out.xs[static_cast<size_t>(i + 1)] -
                         out.xs[static_cast<size_t>(i)];
        delta[static_cast<size_t>(i)] =
            h > 1.0e-9 ? (out.ys[static_cast<size_t>(i + 1)] -
                          out.ys[static_cast<size_t>(i)]) / h : 0.0;
    }
    // 端点切线取最外侧段斜率；内点异号/零斜率 → 水平（局部极值），否则调和平均
    out.ms[0] = delta.front();
    out.ms[static_cast<size_t>(n - 1)] = delta[static_cast<size_t>(n - 2)];
    for (int i = 1; i + 1 < n; ++i) {
        const double d0 = delta[static_cast<size_t>(i - 1)];
        const double d1 = delta[static_cast<size_t>(i)];
        if (d0 * d1 <= 0.0) {
            out.ms[static_cast<size_t>(i)] = 0.0;
        } else {
            const double h0 = out.xs[static_cast<size_t>(i)] -
                              out.xs[static_cast<size_t>(i - 1)];
            const double h1 = out.xs[static_cast<size_t>(i + 1)] -
                              out.xs[static_cast<size_t>(i)];
            const double w0 = 2.0 * h1 + h0;
            const double w1 = h1 + 2.0 * h0;
            out.ms[static_cast<size_t>(i)] =
                (w0 + w1) / (w0 / d0 + w1 / d1);
        }
    }
    // Fritsch–Carlson 限幅：每段两端切线 |m| ≤ 3|δ|，保证段内单调无过冲
    for (int i = 0; i + 1 < n; ++i) {
        const double limit = 3.0 * std::abs(delta[static_cast<size_t>(i)]);
        out.ms[static_cast<size_t>(i)] =
            std::clamp(out.ms[static_cast<size_t>(i)], -limit, limit);
        out.ms[static_cast<size_t>(i + 1)] =
            std::clamp(out.ms[static_cast<size_t>(i + 1)], -limit, limit);
    }
}

/// Hermite 基函数求值（Curve1DCore::monoEval 逐位同源）：首末点之外 hold
/// 端值；X 重合段取后值（垂直跳变）。
double curveMonoEval(const PlaybackSendScheduler::CurveMono& c, double x) {
    const int n = static_cast<int>(c.xs.size());
    if (n == 0) return 0.0;
    if (n == 1 || x <= c.xs.front()) return c.ys.front();
    if (x >= c.xs.back())  return c.ys.back();
    int lo = 0, hi = n - 1;
    while (lo + 1 < hi) { // 二分找 xs[lo] <= x < xs[lo+1]
        const int mid = (lo + hi) / 2;
        if (c.xs[static_cast<size_t>(mid)] <= x) lo = mid; else hi = mid;
    }
    const double h = c.xs[static_cast<size_t>(lo + 1)] -
                     c.xs[static_cast<size_t>(lo)];
    if (h <= 1.0e-9) return c.ys[static_cast<size_t>(lo + 1)];
    const double t = (x - c.xs[static_cast<size_t>(lo)]) / h;
    const double t2 = t * t;
    const double t3 = t2 * t;
    const double h00 = 2.0 * t3 - 3.0 * t2 + 1.0;
    const double h10 = t3 - 2.0 * t2 + t;
    const double h01 = -2.0 * t3 + 3.0 * t2;
    const double h11 = t3 - t2;
    return h00 * c.ys[static_cast<size_t>(lo)]
         + h10 * h * c.ms[static_cast<size_t>(lo)]
         + h01 * c.ys[static_cast<size_t>(lo + 1)]
         + h11 * h * c.ms[static_cast<size_t>(lo + 1)];
}

/// Curve1D 默认形状（节点侧 seedDefaultCurve 同款 0→1 线性斜坡——
/// CurvePath 构造默认是自由曲线点，不合函数语义）。
std::vector<CurvePt> defaultCurve1DPoints() {
    return {{0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f}};
}

} // namespace

// ===========================================================================
// 构造 / 析构
// ===========================================================================
PlaybackSendScheduler::PlaybackSendScheduler(ClockFn clock)
    : clock_(std::move(clock)) {
    worker_ = std::thread([this] { run(); });
}

PlaybackSendScheduler::~PlaybackSendScheduler() {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    // join 后撤销本调度器名下全部 Artnet 状态表桶（最后快照的 owner 令牌
    // ——50Hz 发送泵还在跑，残留桶会持续广播已停止片段的末帧）
    // 【审计 CONC-4 锁序】此处不持 mutex_（worker 已 join，无竞争）；
    // 锁序约定见采纳段 releaseOwner 注释。
    if (current_) {
        for (const auto& s : current_->artnets)
            if (s.owner)
                ArtnetService::getInstance()->releaseOwner(s.owner.get());
    }
}

// ===========================================================================
// GUI 线程入口：快照换血 / seek poke
// ===========================================================================
void PlaybackSendScheduler::installSnapshot(
        std::shared_ptr<const Snapshot> snap) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        pending_ = std::move(snap);
        snapshot_pending_ = true;
    }
    cv_.notify_all();
}

void PlaybackSendScheduler::onSeek(std::int64_t us) {
    {
        std::lock_guard<std::mutex> lk(mutex_);
        seek_us_ = us;
    }
    cv_.notify_all();
}

// ===========================================================================
// DmxDecoder —— DMX 视频解码器（ArtnetClipModel 解码栈移植，FFmpeg 8.1 API）
// ===========================================================================
void PlaybackSendScheduler::DmxDecoder::reset() {
    if (frame)  { av_frame_free(&frame);     frame  = nullptr; }
    if (packet) { av_packet_free(&packet);   packet = nullptr; }
    if (codec)  { avcodec_free_context(&codec); codec = nullptr; }
    if (fmt)    { avformat_close_input(&fmt); fmt = nullptr; }
    opened_path.clear();
    video_stream = -1;
    time_base = video_fps = 0.0;
    w = h = 0;
    dmx.clear();
    last_decoded_ts = INT64_MIN; // 前向免 seek 基线一并失效
}

/// 懒打开 + 校验（ArtnetClipModel::ensureVideoOpened 逐行移植）：宽必须
/// 512（DMX 通道数），高 ≥1（= universe 数），解码器必须是 FFV1。
bool PlaybackSendScheduler::DmxDecoder::ensureOpened(const QString& abs_path) {
    if (opened_path == abs_path && fmt) return true;
    reset();

    const QByteArray path_utf8 = abs_path.toUtf8();
    if (avformat_open_input(&fmt, path_utf8.constData(), nullptr, nullptr) < 0) {
        fmt = nullptr;
        return false;
    }
    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        avformat_close_input(&fmt);
        fmt = nullptr;
        return false;
    }
    for (unsigned i = 0; i < fmt->nb_streams; ++i) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            video_stream = static_cast<int>(i);
            break;
        }
    }
    if (video_stream < 0) { reset(); return false; }

    const AVCodecParameters* par = fmt->streams[video_stream]->codecpar;
    w = par->width;
    h = par->height;
    if (w != 512 || h < 1) { reset(); return false; }

    const AVCodec* codec_desc = avcodec_find_decoder(par->codec_id);
    if (!codec_desc || codec_desc->id != AV_CODEC_ID_FFV1) { reset(); return false; }

    codec = avcodec_alloc_context3(codec_desc);
    if (!codec) { reset(); return false; }
    if (avcodec_parameters_to_context(codec, par) < 0 ||
        avcodec_open2(codec, codec_desc, nullptr) < 0) {
        reset();
        return false;
    }
    frame  = av_frame_alloc();
    packet = av_packet_alloc();
    if (!frame || !packet) { reset(); return false; }

    const AVStream* vs = fmt->streams[video_stream];
    time_base = av_q2d(vs->time_base);
    video_fps = av_q2d(vs->r_frame_rate);
    if (video_fps <= 0) video_fps = 25.0; // 异常流兜底（与时间轴基准一致）

    // Universe 缓冲初始化（一行 = 一个 universe，各 512 字节清零）
    dmx.clear();
    dmx.reserve(static_cast<size_t>(h));
    for (int i = 0; i < h; ++i) {
        QByteArray u;
        u.resize(512);
        u.fill(char(0x00));
        dmx.push_back(u);
    }
    opened_path = abs_path;
    return true;
}

/// 定位 + 解码一帧（ArtnetClipModel::readFrameAt 逐行移植）：秒 → 流时间戳
/// → av_seek_frame(BACKWARD) + flush → 读解。
/// 【审计 PERF-2 前向免 seek】FFV1 全 I 帧无参考依赖——上次解出帧之后、
/// 步进 ≤2 帧间隔的目标（连续播放/补帧 gap≤8 的每帧步进）直接顺序
/// av_read_frame 到目标时戳帧，跳过 av_seek_frame + avcodec_flush_buffers
/// （磁盘 seek + 内核调用 25-200 次/s → 0）。命中判据：解出帧 pts 与
/// target 半帧吻合；不吻合（跳变/时戳漂移）当场回退 seek 路径——语义与
/// 旧实现逐位一致。非前向目标（scrub 回退/换序列/首次）一律走原路径。
bool PlaybackSendScheduler::DmxDecoder::readFrameAt(double seconds) {
    if (!fmt || !codec || time_base <= 0) return false;
    const int64_t target_ts = static_cast<int64_t>(seconds / time_base);
    // 帧间隔（时间戳域）：1/fps 秒 × (1/time_base) ts/秒
    const int64_t frame_step = (video_fps > 0)
        ? llround(1.0 / (video_fps * time_base)) : 0;
    const int64_t half_step =
        frame_step > 0 ? std::max<int64_t>(frame_step / 2, 1) : 0;
    bool forward = (frame_step > 0 && last_decoded_ts != INT64_MIN &&
                    target_ts > last_decoded_ts &&
                    target_ts - last_decoded_ts <= 2 * frame_step);
    if (!forward) {
        if (av_seek_frame(fmt, video_stream, target_ts,
                          AVSEEK_FLAG_BACKWARD) < 0)
            return false;
        avcodec_flush_buffers(codec);
    }

    while (av_read_frame(fmt, packet) >= 0) {
        if (packet->stream_index == video_stream) {
            if (avcodec_send_packet(codec, packet) < 0) {
                av_packet_unref(packet);
                continue;
            }
            const int ret = avcodec_receive_frame(codec, frame);
            av_packet_unref(packet);
            if (ret == 0) {
                last_decoded_ts = frame->pts;
                if (!forward ||
                    llabs(frame->pts - target_ts) <= half_step)
                    return true; // 前向命中 / seek 路径首帧（同旧语义）
                // 前向模式但帧不对位（跳变/时戳漂移）：当场回退 seek
                // 重定位（本帧弃用——正确性优先于已付的顺序读）
                forward = false;
                if (av_seek_frame(fmt, video_stream, target_ts,
                                  AVSEEK_FLAG_BACKWARD) < 0)
                    return false;
                avcodec_flush_buffers(codec);
                continue;
            }
            if (ret == AVERROR(EAGAIN)) continue;
            return false;
        }
        av_packet_unref(packet);
    }
    return false;
}

/// 当前解码帧 → dmx（ArtnetClipModel::extractDmx 逐行移植）：灰度（GRAY8）
/// 直读每列像素；非灰度（兼容旧 RGBA 布局）取 R 通道。
/// 【2026-11-27 性能】复用 dmx[universe] 已分配 QByteArray（ensureOpened
/// 路径 reserve(h)+push_back 已就位）——原每帧每 universe 新建 512B 满载
/// 分配，播放期 50Hz×universe 数次堆分配白付。
void PlaybackSendScheduler::DmxDecoder::extractDmx() {
    if (!frame || !frame->data[0]) return;
    const int usable_width = std::min(w, 512);
    for (int universe = 0; universe < h; ++universe) {
        QByteArray& out = dmx[static_cast<size_t>(universe)]; // 复用缓冲
        out.fill(char(0x00));
        const uint8_t* row = frame->data[0] + universe * frame->linesize[0];
        if (frame->format == AV_PIX_FMT_GRAY8) {
            // 【2026-12-07 审计 PERF-11】GRAY8 行内连续——整行 memcpy 替换
            // 逐字节循环（w 恒 512 已由 ensureOpened 校验）；RGBA 步长 4
            // 不连续，保持逐通道取 R。
            memcpy(out.data(), row, static_cast<size_t>(usable_width));
        } else {
            for (int col = 0; col < usable_width; ++col)
                out[col] = char(row[col * 4]); // RGBA 步长 4，取 R 通道
        }
    }
}

// ===========================================================================
// 线程主循环
// ===========================================================================
void PlaybackSendScheduler::run() {
    // 【兜底壳（2026-12-07 审计 CONC-1）】本类线程函数原实现全文件 0 个
    // try/catch——任何异常穿出线程函数 = std::terminate 全进程崩溃（WER
    // c0000409 同款形态；同库 MpegTsSender/IngestBase 均有兜底壳，唯此处
    // 缺席）。壳化后：正常/异常退出都置 alive_=false（CONC-2 静默失效面
    // 可诊断），主循环常见异常源另有锁外执行段内层网（不杀线程）。
    alive_.store(true, std::memory_order_release);
    try {
        runGuarded();
    } catch (const std::exception& e) {
        std::fprintf(stderr,
                     "send-scheduler: worker thread EXITED on exception: %s\n",
                     e.what());
        std::fflush(stderr);
    } catch (...) {
        std::fprintf(stderr,
                     "send-scheduler: worker thread EXITED on unknown "
                     "exception\n");
        std::fflush(stderr);
    }
    alive_.store(false, std::memory_order_release);
}

void PlaybackSendScheduler::runGuarded() {
    // ---- worker 线程私有 QJSEngine（QObject 亲和当前线程；PI/E 全局一次
    // ——MappingClipModel ctor 同源；多序列顺序求值共享；快照换血不重建）----
    QJSEngine engine;
    engine.globalObject().setProperty(QStringLiteral("PI"), M_PI);
    engine.globalObject().setProperty(QStringLiteral("E"),  M_E);

    // ---- 运行态（worker 局部；快照采纳时与快照下标对齐重建）--------------
    std::vector<MappingRun> mruns;
    std::vector<ArtnetRun>  aruns;
    std::vector<CurveRun>   cruns;
    // 解码器按绝对路径缓存（跨快照复用——同路径视频不因编辑重开）
    std::unordered_map<QString, std::shared_ptr<DmxDecoder>> dec_cache;

    bool hr_timer = false; // timeBeginPeriod(1) 生效标志

    // ---- 拍级探针（审计 PERF-1a；MS_SCHED_DBG=1 时每拍打印本拍累计）----
    // 目的：把「JS 求值」与「DMX seek+解码」两个热点在调度线程的占比
    // 直接量化（费敏杰 PERF-1/PERF-2 的实测前置）。
    QElapsedTimer perf_timer;
    perf_timer.start();
    qint64 perf_eval_ns  = 0; // 本拍 JS 求值累计
    int    perf_evals    = 0; // 本拍 evaluate 次数
    qint64 perf_dmx_ns   = 0; // 本拍 DMX readFrameAt 累计
    int    perf_dmx_reads = 0;

    // ---- 单条消息求值（Mapping/Curve 共享链：[ 列表 with(Math) / Int /
    // Float / String 四态——emitMappingFrame/emitCurveFrame 同构复用）-----
    auto jsEval = [&](const QString& code) -> QJSValue {
        ++perf_evals;
        const qint64 t0 = perf_timer.nsecsElapsed();
        QJSValue r = engine.evaluate(code);
        perf_eval_ns += perf_timer.nsecsElapsed() - t0;
        return r;
    };

    // ---- 表达式预编译（审计 PERF-1b）：快照采纳时把每条非空表达式一次
    // 编译成 function(){ with(Math) { return (expr); } }，每帧只 call——
    // 消除「同文逐帧 parse+compile」。编译形态与运行期 with(Math) 语义
    // 一致（Math 属性被 with 供入作用域，globalObject 的 $percent/$frame/
    // $x.. 不被遮蔽）。编译失败/字符串直发/空表达式 = ok=false，运行期走
    // engine.evaluate 原路径（行为与旧实现逐位一致，含错误语义）。
    // QJSValue 绑定 worker 私有 engine；缓存存 MappingRun/CurveRun 内随
    // 快照换血 assign 重建——严禁跨 engine 存活（审计点名生命周期雷）。
    auto compileEntry = [&](const MappingEntry& e,
                            MappingRun::Compiled& c) {
        const QString trimmed = e.expression.trimmed();
        if (trimmed.isEmpty()) return;                 // Curve 空=List 直发
        if (e.type == QLatin1String("String")) return; // 原文直发不编译
        const QString body = trimmed.startsWith(QLatin1Char('['))
                                 ? trimmed             // 列表：trim 同旧
                                 : e.expression;       // 标量：未 trim 同旧
        const QJSValue fn = engine.evaluate(
            QStringLiteral("(function() { with(Math) { return (%1); } })")
                .arg(body));
        c.ok = fn.isCallable();
        if (c.ok) c.fn = fn;
    };
    // pre = 该条目预编译函数（快照采纳时建；空/编译失败 → evaluate 路径）
    auto jsEvalCompiled = [&](const MappingRun::Compiled* pre,
                              const QString& fallback_code) -> QJSValue {
        if (pre && pre->ok) {
            ++perf_evals;
            const qint64 t0 = perf_timer.nsecsElapsed();
            QJSValue r = pre->fn.call();
            perf_eval_ns += perf_timer.nsecsElapsed() - t0;
            return r;
        }
        return jsEval(fallback_code);
    };
    auto evalEntry = [&](const MappingEntry& e,
                         const MappingRun::Compiled* pre,
                         OSCMessage& m) {
        const QString trimmed = e.expression.trimmed();
        if (trimmed.startsWith(QLatin1Char('['))) {
            // 列表：with(Math) 求值（报错/非数组回退 JSON 直解→空列表）
            m.type  = QStringLiteral("List");
            const QJSValue result = jsEvalCompiled(
                pre, QStringLiteral("with(Math) { (%1) }").arg(trimmed));
            QVariantList list;
            if (!result.isError() && result.isArray()) {
                const int n =
                    result.property(QStringLiteral("length")).toInt();
                list.reserve(n);
                for (int i = 0; i < n; ++i) {
                    const QJSValue el = result.property(i);
                    if (el.isNumber())      list.append(el.toNumber());
                    else if (el.isBool())   list.append(el.toBool());
                    else                    list.append(el.toString());
                }
            } else {
                const QJsonDocument doc =
                    QJsonDocument::fromJson(trimmed.toUtf8());
                if (doc.isArray()) list = doc.array().toVariantList();
            }
            m.value = list;
        } else if (e.type == QLatin1String("Int")) {
            const QJSValue r = jsEvalCompiled(
                pre, QStringLiteral("with(Math) { %1 }").arg(e.expression));
            m.type  = QStringLiteral("Int");
            m.value = r.isError() ? 0 : r.toInt();
        } else if (e.type == QLatin1String("Float")) {
            const QJSValue r = jsEvalCompiled(
                pre, QStringLiteral("with(Math) { %1 }").arg(e.expression));
            m.type  = QStringLiteral("Float");
            m.value = r.isError() ? 0.0 : r.toNumber();
        } else {
            // String：表达式原文直发（不修剪——控件同口径）
            m.type  = QStringLiteral("String");
            m.value = e.expression;
        }
    };

    // ---- Mapping 单帧求值 + 发送（emitForFrame/evaluateAndSend/evalList
    // 逐行复刻；tUs = 帧代表时刻）------------------------------------------
    auto emitMappingFrame = [&](const MappingSeq& seq, MappingRun& run,
                                std::int64_t t_us) {
        const std::int64_t frame = QtTimeline::usToFrames(t_us);
        if (frame == run.last_frame) return; // 同帧去重（帧域语义）
        run.last_frame = frame;

        const std::int64_t st  = seq.start_us;
        const std::int64_t len = seq.end_us - seq.start_us;
        const double percent = len > 0 ? double(t_us - st) / double(len) : 0.0;
        const int rel_frame =
            static_cast<int>(QtTimeline::usToFrames(t_us - st));
        engine.globalObject().setProperty(QStringLiteral("$percent"), percent);
        engine.globalObject().setProperty(QStringLiteral("$frame"), rel_frame);

        for (size_t ei = 0; ei < seq.entries.size(); ++ei) {
            const auto& e = seq.entries[ei];
            OSCMessage m;
            m.address = e.address;
            // PERF-1b：下标对齐的预编译函数（compiled 与 entries 同长——
            // 快照采纳时对齐构建；不等长防御一律走 evaluate 路径）
            const MappingRun::Compiled* pre =
                (ei < run.compiled.size()) ? &run.compiled[ei] : nullptr;
            evalEntry(e, pre, m);
            StatusContainer::instance()->parseOSC(m);
        }
    };

    // ---- Curve 单帧求值 + 发送（节点侧 CurveClipModel::publishAt +
    // Mapping 求值链同构）：fraction = 片段内进度 → 按维度求值（dim 2/3 =
    // 弧长样本表二分插值取位置；dim 1 = 单调切线表 y=f(progress)）→ 维度
    // 化变量注入（3=$x/$y/$z、2=$x/$y、1=$value）→ 表达式空 = List
    // [x,y,z]/[x,y]/[value]（维度即输出载荷长度）------
    auto emitCurveFrame = [&](const CurveSeq& seq, CurveRun& run,
                              std::int64_t t_us) {
        const std::int64_t frame = QtTimeline::usToFrames(t_us);
        if (frame == run.last_frame) return; // 同帧去重（帧域语义）
        run.last_frame = frame;

        const std::int64_t st  = seq.start_us;
        const std::int64_t len = seq.end_us - seq.start_us;
        const double fraction = len > 0 ? double(t_us - st) / double(len) : 0.0;
        const int rel_frame =
            static_cast<int>(QtTimeline::usToFrames(t_us - st));
        // 维度化求值：1D = f(progress) 单调插值（值域 hold；x/y/z 三元组
        // 仍按 (progress, value, 0) 填充——dim 1 的 $x/$y 不注入但 List
        // 载荷直接取分量，语义见下）；2D = 弧长插值（z 恒 0）；3D = 现状
        std::array<double, 3> pos{0.0, 0.0, 0.0};
        if (seq.dim == 1) {
            pos = {fraction, curveMonoEval(run.mono, fraction), 0.0};
        } else {
            pos = curvePositionAt(run.sample_pos, run.sample_dist,
                                  run.arc_length, fraction);
        }

        engine.globalObject().setProperty(QStringLiteral("$percent"), fraction);
        engine.globalObject().setProperty(QStringLiteral("$frame"), rel_frame);
        if (seq.dim == 1) {
            // 一维投影：X 轴即进度（0~1），输出 = 曲线在进度处的 Y 单值
            //（节点体系 Curve1D outData 同语义）——$x/$y/$z 不注入（函数
            // 语义无自由 x），单值经 $value 取用
            engine.globalObject().setProperty(QStringLiteral("$value"), pos[1]);
        } else {
            engine.globalObject().setProperty(QStringLiteral("$x"), pos[0]);
            engine.globalObject().setProperty(QStringLiteral("$y"), pos[1]);
            if (seq.dim == 3)
                engine.globalObject().setProperty(QStringLiteral("$z"), pos[2]);
        }

        for (size_t ei = 0; ei < seq.entries.size(); ++ei) {
            const auto& e = seq.entries[ei];
            OSCMessage m;
            m.address = e.address;
            const QString trimmed = e.expression.trimmed();
            if (trimmed.isEmpty()) {
                // 表达式空 = List（维度即载荷：[value]/[x,y]/[x,y,z]——
                // 节点侧 publishAt 默认载荷同族）
                m.type  = QStringLiteral("List");
                if (seq.dim == 1) {
                    m.value = QVariantList{pos[1]};
                } else if (seq.dim == 2) {
                    m.value = QVariantList{pos[0], pos[1]};
                } else {
                    m.value = QVariantList{pos[0], pos[1], pos[2]};
                }
            } else {
                const MappingRun::Compiled* pre =
                    (ei < run.compiled.size()) ? &run.compiled[ei] : nullptr;
                evalEntry(e, pre, m);
            }
            StatusContainer::instance()->parseOSC(m);
        }
    };

    // ---- Artnet 单视频帧解码 + 发送（emitVideoFrame/sendFrames 逐行复刻；
    // vid_frame = 相对视频帧号去重键）--------------------------------------
    auto emitArtnetVideoFrame = [&](const ArtnetSeq& seq, ArtnetRun& run,
                                    double seconds, std::int64_t vid_frame) {
        if (vid_frame == run.last_video_frame) return; // 同视频帧去重
        if (!run.dec) return;
        const QString abs_path = AppConstants::MEDIA_LIBRARY_STORAGE_DIR +
                                 QStringLiteral("/") + seq.file;
        if (!run.dec->ensureOpened(abs_path)) return;
        { // 【PERF-1a 探针】readFrameAt（seek+demux+decode）拍级耗时
            const qint64 t0 = perf_timer.nsecsElapsed();
            const bool ok = run.dec->readFrameAt(seconds);
            perf_dmx_ns += perf_timer.nsecsElapsed() - t0;
            ++perf_dmx_reads;
            if (!ok) return;
        }
        run.dec->extractDmx();

        ArtnetService* svc = ArtnetService::getInstance();
        const int universe_count = std::min<int>(
            static_cast<int>(run.dec->dmx.size()), run.dec->h);
        // 【2026-11-27 性能】同拍同帧时间戳一次取值——原每 universe 调一次
        // QDateTime::currentMSecsSinceEpoch（系统时间调用 ×universe 数）
        const qint64 now_ms = QDateTime::currentMSecsSinceEpoch();
        for (int idx = 0; idx < universe_count; ++idx) {
            ArtnetFrame f;
            f.host      = seq.host;
            f.sequence  = 0; // 占位——发送侧自增
            f.timestamp = now_ms;
            f.universe  = static_cast<quint16>(seq.start_universe + idx);
            f.setDmxData(run.dec->dmx[static_cast<size_t>(idx)]);
            svc->updateFrame(f, seq.owner.get());
        }
        run.last_video_frame = vid_frame;
    };

    // ---- Artnet 序列一拍推进（onPlayheadAdvanced 补帧结构逐位同源；
    // 出区间不复位——状态表保持末帧 50Hz 重发）------------------------------
    auto tickArtnetSeq = [&](const ArtnetSeq& seq, ArtnetRun& run,
                             std::int64_t now_us) {
        if (now_us < seq.start_us || now_us >= seq.end_us) return; // [st,en)
        if (seq.file.isEmpty() || !seq.owner) return;
        if (!run.dec) return; // 快照采纳时未建（文件为空等）
        const double fps = run.dec->video_fps;
        if (run.last_video_frame >= 0 && fps > 0) {
            const std::int64_t f_now =
                llround(double(now_us - seq.start_us) / 1e6 * fps);
            const std::int64_t gap = f_now - run.last_video_frame;
            if (gap > 1 && gap <= 8) { // kMaxCatchupFrames（Artnet 同族）
                for (std::int64_t f = run.last_video_frame + 1; f < f_now; ++f)
                    emitArtnetVideoFrame(seq, run, double(f) / fps, f);
            }
        }
        const double seconds = double(now_us - seq.start_us) / 1e6;
        emitArtnetVideoFrame(seq, run, seconds,
                             llround(seconds * std::max(fps, 0.0)));
    };

    // ---- Mapping 序列一拍推进（onPlayheadAdvanced 补帧结构逐位同源；
    // 出区间复位去重）------------------------------------------------------
    auto tickMappingSeq = [&](const MappingSeq& seq, MappingRun& run,
                              std::int64_t now_us) {
        if (now_us < seq.start_us || now_us > seq.end_us) { // [st,en] 双闭
            run.last_frame = -1; // 出区间复位（再进 = 重新触发）
            return;
        }
        const std::int64_t f_now = QtTimeline::usToFrames(now_us);
        if (run.last_frame >= 0 && run.last_frame < f_now) {
            // 补帧：上帧之后第一个不早于区间起点的帧；代表时刻 clamp 到 st
            const std::int64_t f_from = std::max(
                run.last_frame + 1, QtTimeline::usToFrames(seq.start_us));
            if (f_now - f_from < 120) { // kMaxCatchupFrames（Mapping）
                for (std::int64_t f = f_from; f < f_now; ++f)
                    emitMappingFrame(
                        seq, run,
                        std::max(QtTimeline::framesToUs(static_cast<int>(f)),
                                 seq.start_us));
            }
        }
        emitMappingFrame(seq, run, now_us); // 末帧（now 本尊）
    };

    // ---- Curve 序列一拍推进（tickMappingSeq 同构；[st,en] 双闭、帧域
    // 去重、出区间复位——曲线区间语义与 Mapping 完全一致）------------------
    auto tickCurveSeq = [&](const CurveSeq& seq, CurveRun& run,
                            std::int64_t now_us) {
        if (now_us < seq.start_us || now_us > seq.end_us) { // [st,en] 双闭
            run.last_frame = -1; // 出区间复位（再进 = 重新触发）
            return;
        }
        const std::int64_t f_now = QtTimeline::usToFrames(now_us);
        if (run.last_frame >= 0 && run.last_frame < f_now) {
            const std::int64_t f_from = std::max(
                run.last_frame + 1, QtTimeline::usToFrames(seq.start_us));
            if (f_now - f_from < 120) { // kMaxCatchupFrames（Mapping 同族）
                for (std::int64_t f = f_from; f < f_now; ++f)
                    emitCurveFrame(
                        seq, run,
                        std::max(QtTimeline::framesToUs(static_cast<int>(f)),
                                 seq.start_us));
            }
        }
        emitCurveFrame(seq, run, now_us); // 末帧（now 本尊）
    };

    // ---- 主循环 -----------------------------------------------------------
    std::unique_lock<std::mutex> lk(mutex_);
    while (!quit_) {
        // ---- 决定唤醒时刻：min(下一帧格边界, now+5ms)；空闲 20ms 轮询；
        // 命令待办立即醒。锁内读时钟：clock lambda 只触 runtime/preview 各自
        // 内部锁（与本锁无环；preview playheadUs 锁外调时钟已防自锁）------
        const std::int64_t ph = clock_();
        const auto now_tp = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point wake_tp;
        if (seek_us_ >= 0 || snapshot_pending_) {
            wake_tp = now_tp; // 命令待办：不睡
        } else if (ph < 0) {
            wake_tp = now_tp + std::chrono::milliseconds(20);
            if (hr_timer) { timeEndPeriod(1); hr_timer = false; }
            // 空闲复位：Mapping/Curve 出区间语义（下次播放从当前帧重新
            // 触发）；Artnet 不复位（离开不清零——状态表保持末帧重发）
            for (auto& r : mruns) r.last_frame = -1;
            for (auto& r : cruns) r.last_frame = -1;
        } else {
            if (!hr_timer) { timeBeginPeriod(1); hr_timer = true; }
            // 下一帧格边界（PAL 25fps：帧 k 占 [framesToUs(k), framesToUs(k+1))
            // ——帧边界醒 = 帧时距内零误差；钳 5ms 保命令响应上限）
            std::int64_t dt_us =
                QtTimeline::framesToUs(
                    static_cast<int>(QtTimeline::usToFrames(ph) + 1)) - ph;
            if (dt_us < 1)    dt_us = 1;
            if (dt_us > 5000) dt_us = 5000;
            wake_tp = now_tp + std::chrono::microseconds(dt_us);
        }
        cv_.wait_until(lk, wake_tp, [this] {
            return quit_ || seek_us_ >= 0 || snapshot_pending_;
        });
        if (quit_) break;

        // ---- 采纳快照（换血）：旧 Artnet 桶撤销 → 新快照生效 → 运行态重建
        // （last 基线丢弃 = 下拍按当前帧重发，旧 applyPayload 复位同口径）--
        if (snapshot_pending_) {
            snapshot_pending_ = false;
            std::shared_ptr<const Snapshot> old = current_;
            current_ = pending_;
            pending_.reset();
            if (old) {
                // 【审计 CONC-4 锁序】此处持 mutex_ 调 releaseOwner（内部触
                // ArtnetService 锁）——锁序恒为 mutex_ → Artnet 内部锁，单向
                // 无反向获取，无死锁环；析构路径（join 后）则不持锁调用。
                for (const auto& s : old->artnets)
                    if (s.owner)
                        ArtnetService::getInstance()->releaseOwner(
                            s.owner.get());
            }
            const size_t nm = current_ ? current_->mappings.size() : 0;
            const size_t na = current_ ? current_->artnets.size() : 0;
            const size_t nc = current_ ? current_->curves.size() : 0;
            mruns.assign(nm, MappingRun{});
            aruns.assign(na, ArtnetRun{});
            cruns.assign(nc, CurveRun{});
            if (current_) {
                // 【审计 PERF-1b】表达式预编译（快照采纳时一次编译成
                // function，每帧 call——与 entries 下标对齐；QJSValue 绑
                // 定 worker 私有 engine，随 mruns/cruns assign 换血重建）
                for (size_t i = 0; i < nm; ++i) {
                    const auto& es = current_->mappings[i].entries;
                    auto& comp = mruns[i].compiled;
                    comp.assign(es.size(), {});
                    for (size_t j = 0; j < comp.size(); ++j)
                        compileEntry(es[j], comp[j]);
                }
                for (size_t i = 0; i < nc; ++i) {
                    const auto& es = current_->curves[i].entries;
                    auto& comp = cruns[i].compiled;
                    comp.assign(es.size(), {});
                    for (size_t j = 0; j < comp.size(); ++j)
                        compileEntry(es[j], comp[j]);
                }
                // Curve 样本表（快照采纳时一次构建——worker 私有；空
                // points = 默认曲线，与模型镜像 fromJson→resetToDefault
                // 同语义）。【三维分化】dim==1（Curve1D）走单调切线表
                //（y=f(progress)，无弧长样本表）；2/3 走弧长样本表。
                for (size_t i = 0; i < nc; ++i) {
                    const auto& seq = current_->curves[i];
                    std::vector<CurvePt> pts = seq.points;
                    if (pts.empty()) {
                        pts = (seq.dim == 1) ? defaultCurve1DPoints()
                                             : defaultCurvePoints();
                    }
                    if (seq.dim == 1) {
                        buildCurveMono(pts, cruns[i].mono);
                    } else {
                        buildCurveSamples(pts, seq.closed,
                                          cruns[i].sample_pos,
                                          cruns[i].sample_dist,
                                          cruns[i].arc_length);
                    }
                }
                for (size_t i = 0; i < na; ++i) {
                    const auto& seq = current_->artnets[i];
                    if (seq.file.isEmpty()) continue;
                    const QString abs_path =
                        AppConstants::MEDIA_LIBRARY_STORAGE_DIR +
                        QStringLiteral("/") + seq.file;
                    auto it = dec_cache.find(abs_path);
                    if (it == dec_cache.end()) {
                        it = dec_cache
                                 .emplace(abs_path,
                                          std::make_shared<DmxDecoder>())
                                 .first;
                    }
                    aruns[i].dec = it->second;
                }
                // 缓存清理：新快照未引用的路径出缓存（防文件删除后滞留）
                for (auto it = dec_cache.begin(); it != dec_cache.end();) {
                    bool used = false;
                    for (const auto& s : current_->artnets) {
                        if (!s.file.isEmpty() &&
                            AppConstants::MEDIA_LIBRARY_STORAGE_DIR +
                                    QStringLiteral("/") + s.file ==
                                it->first) {
                            used = true;
                            break;
                        }
                    }
                    it = used ? std::next(it) : dec_cache.erase(it);
                }
            }
            if (schedDbg()) {
                std::fprintf(stderr,
                             "sched-dbg: snapshot adopt mappings=%zu "
                             "artnets=%zu curves=%zu\n",
                             nm, na, nc);
                std::fflush(stderr);
            }
        }

        // ---- 本拍时刻：seek poke 优先（暂停态求值一帧 / 播放态作提示），
        // 否则现读主时钟（一切以时钟为准——不积分不预测）--------------------
        std::int64_t now_us = -1;
        if (seek_us_ >= 0) {
            now_us = seek_us_;
            seek_us_ = -1;
            if (schedDbg()) {
                std::fprintf(stderr, "sched-dbg: seek poke us=%lld\n",
                             (long long)now_us);
                std::fflush(stderr);
            }
        } else {
            now_us = clock_();
        }
        if (now_us < 0 || !current_) continue; // 空闲拍 / 无快照

        // ---- 执行（锁外：求值/解码/发送都是慢活，不挡 GUI 快照交接）-------
        // 【内层异常网（审计 CONC-1）】本段是主要异常源（parseOSC/JS 求值/
        // FFmpeg 解码/网络发送/bad_alloc）——单条异常只跳过本拍剩余序列并
        // 限频记日志，线程存活下一拍继续（run() 外层壳是最后防线）。
        lk.unlock();
        try {
            const size_t nm = std::min(mruns.size(), current_->mappings.size());
            for (size_t i = 0; i < nm; ++i)
                tickMappingSeq(current_->mappings[i], mruns[i], now_us);
            const size_t na = std::min(aruns.size(), current_->artnets.size());
            for (size_t i = 0; i < na; ++i)
                tickArtnetSeq(current_->artnets[i], aruns[i], now_us);
            const size_t nc = std::min(cruns.size(), current_->curves.size());
            for (size_t i = 0; i < nc; ++i)
                tickCurveSeq(current_->curves[i], cruns[i], now_us);
        } catch (const std::exception& e) {
            static thread_local int burst = 0; // 限频：前 10 条全记，后百分之一
            if (++burst <= 10 || burst % 100 == 0)
                std::fprintf(stderr,
                             "send-scheduler: tick exception #%d: %s\n",
                             burst, e.what());
        } catch (...) {
            static thread_local int burst = 0;
            if (++burst <= 10 || burst % 100 == 0)
                std::fprintf(stderr,
                             "send-scheduler: tick unknown exception #%d\n",
                             burst);
        }
        lk.lock();
        // 【PERF-1a 探针】拍级热点汇总（MS_SCHED_DBG=1 才有输出）：JS 求值
        // 与 DMX seek+read 两个热点在调度线程的耗时分布——PERF-1b 预编译与
        // PERF-2 免 seek 的收益基线
        if (schedDbg() && (perf_evals || perf_dmx_reads)) {
            std::fprintf(stderr,
                         "sched-dbg: beat us=%lld eval=%lldns/%d "
                         "dmx=%lldns/%d\n",
                         (long long)now_us, (long long)perf_eval_ns,
                         perf_evals, (long long)perf_dmx_ns,
                         perf_dmx_reads);
            std::fflush(stderr);
        }
        perf_eval_ns = perf_evals = 0;
        perf_dmx_ns = 0;
        perf_dmx_reads = 0;
    }
    // 高分辨率时钟归还兜底（正常路径在空闲分支已归还）
    if (hr_timer) timeEndPeriod(1);
}

} // namespace ms
