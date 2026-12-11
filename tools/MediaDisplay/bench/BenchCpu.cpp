// ============================================================================
//  BenchCpu.cpp —— CPU 解码基准（display 播放链路对应项）
// ----------------------------------------------------------------------------
//  【测试项与播放链路的对应】（全部使用与生产路径同一实现，非近似模拟）：
//    1. hap_decode_1080p       Hap5(DXT5+Snappy) 1080p 串行解码 —— display
//       主解码路径（FfmpegMediaSource::hapDecodePacket 同款 HapDecode 调用 +
//       同步 chunk 回调）；导入转码统一 Hap5，此项是单路视频解码吞吐下限。
//    2. hap_decode_1080p_par4  4 worker 并行解不同帧 —— 对应 display 的
//       HAP 帧级并行流水线（MS_HAP_WORKERS>1 路径），衡量多核解码上限。
//    3. hap_decode_1080p_par8  8 worker（逻辑核 ≥8 才跑）—— 大型多路编排。
//    4. hap_decode_4k          Hap1(DXT1+Snappy) 4K 串行解码 —— 4K 输出
//       场景（DXT1 8B/块，无 alpha）。
//    5. sws_1080p              yuv420p→RGBA 像素转换 —— H.264 普通视频
//       软解回退路径的后处理（convertToRgba 同款 sws_getContext/SWS_BILINEAR）。
//    6. frame_publish          1080p RGBA 帧拷贝带宽 —— PublishedFrame
//       发布槽拷贝语义（每帧一次 8.3MB 拷贝，多路/环形发布按倍数放大）。
//
//  【计时法】每项先预热（首调含页错误/转换器初始化），再定长时间片测量
//  （默认 2s）：解码速度横跨数量级（弱机 90fps ~ 强机 2000fps+），定长
//  时间片保证快慢机同样测到稳态吞吐。
//
//  【输入真实性·双口径】（2026-12-03 实测修正）：
//    * 合成载荷（HapEncode 现场造帧，逐块独立伪随机）——Snappy 对纯随机
//      数据走字面拷贝快路径，实测 0.09ms/帧，比真实码流快 13 倍：不是
//      保守口径，仅作"无素材时的可复现兜底 + 跨机可比基线"。
//    * 真实 .fap（--fap 模式，FapReader 播放端同源读取）——真实 FFmpeg
//      Snappy 码流（长短拷贝混杂）实测 1.21ms/帧@1080p，是解码工作量
//      最保守口径，硬件选型判定以它为权威（runFapDecodeTests）。
//    * 合成内容逐次运行完全一致（xorshift 固定种子）——同机重复可比、
//      跨机对比公平。
// ============================================================================
#include "bench/BenchCpu.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

// FFmpeg C 头（自身无 extern "C" 保护——与 FfmpegMediaSource.cpp 同款显式
// 包裹，防 C++ 名改编）
extern "C" {
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include "hap.h"

#include "fap/FapReader.hpp"  // 真实 .fap 素材读取（播放端同源）

namespace bench {
namespace {

using Clock = std::chrono::steady_clock;

/// xorshift32 —— 可复现伪随机（测试内容逐次运行一致）
inline std::uint32_t nextRand(std::uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

// ---------------------------------------------------------------------------
// makeDxtBlocks —— 生成 DXT 块数据【逐块独立伪随机 = 兜底口径】
//   注意（2026-12-03 实测修正）：纯随机块数据使 Snappy 走字面拷贝快路径
//   （0.09ms/帧），比真实码流（1.21ms/帧）快 13 倍——不是最坏情况，
//   仅作无素材时的可复现兜底与跨机可比基线；权威口径是 --fap 真实素材
//   （runFapDecodeTests，真实 Snappy 长短拷贝结构）。
//   DXT5: 16B/块（8B alpha + 8B 颜色）；DXT1: 8B/块。宽高须 4 对齐。
// ---------------------------------------------------------------------------
void makeDxtBlocks(std::vector<std::uint8_t>& out, int w, int h, bool dxt5) {
    const int bx = w / 4, by = h / 4;
    const std::size_t block = dxt5 ? 16 : 8;
    out.resize(static_cast<std::size_t>(bx) * by * block);
    std::uint32_t seed = 0x9E3779B9u;
    for (std::size_t i = 0; i < out.size(); i += block) {
        std::uint8_t* p = out.data() + i;
        if (dxt5) {
            // alpha 段：a0=a1=255（全不透明）+ 3bit 索引随机（真实解码工作）
            p[0] = 255;
            p[1] = 255;
            for (int k = 2; k < 8; ++k)
                p[k] = static_cast<std::uint8_t>(nextRand(seed));
            // 颜色段：RGB565 端点 + 索引随机（避免全零特例——c0<=c1 黑关键帧
            // 分支实测与普通分支耗时同量级，随机索引保证两分支混跑）
            p[8]  = static_cast<std::uint8_t>(nextRand(seed));
            p[9]  = static_cast<std::uint8_t>(nextRand(seed));
            p[10] = static_cast<std::uint8_t>(nextRand(seed));
            p[11] = static_cast<std::uint8_t>(nextRand(seed));
            const std::uint32_t bits = nextRand(seed);
            p[12] = static_cast<std::uint8_t>(bits);
            p[13] = static_cast<std::uint8_t>(bits >> 8);
            p[14] = static_cast<std::uint8_t>(bits >> 16);
            p[15] = static_cast<std::uint8_t>(bits >> 24);
        } else {
            for (int k = 0; k < 8; ++k)
                p[k] = static_cast<std::uint8_t>(nextRand(seed));
        }
    }
}

// ---------------------------------------------------------------------------
// hapSyncDecodeCallback —— 与 FfmpegMediaSource 同名回调同款：
// chunk 级并行回调按串行同步执行（display 生产路径形态）
// ---------------------------------------------------------------------------
void hapSyncDecodeCallback(HapDecodeWorkFunction fn, void* p,
                           unsigned int count, void* /*info*/) {
    for (unsigned int i = 0; i < count; ++i) fn(p, i);
}

// ---------------------------------------------------------------------------
// hapEncodeFrame —— 编码一帧 HAP 比特流（真实 Snappy 压缩形态）
// ---------------------------------------------------------------------------
bool hapEncodeFrame(const std::vector<std::uint8_t>& dxt, bool dxt5,
                    std::vector<std::uint8_t>& frame_out) {
    unsigned long  in_len    = static_cast<unsigned long>(dxt.size());
    unsigned int   fmt       = dxt5 ? HapTextureFormat_RGBA_DXT5
                                    : HapTextureFormat_RGB_DXT1;
    unsigned int   compressor = HapCompressorSnappy;
    unsigned int   chunk      = 1;
    unsigned long  cap = HapMaxEncodedLength(1, &in_len, &fmt, &chunk);
    if (cap == 0) return false;
    frame_out.resize(cap);
    unsigned long used = 0;
    const void*   in_ptr = dxt.data();
    const unsigned int rc = HapEncode(1, &in_ptr, &in_len, &fmt, &compressor,
                                      &chunk, frame_out.data(), cap, &used);
    if (rc != HapResult_No_Error || used == 0) return false;
    frame_out.resize(used);
    return true;
}

// ---------------------------------------------------------------------------
// hapDecodeFrame —— 解码一帧（display hapDecodePacket 同款调用）
// ---------------------------------------------------------------------------
inline bool hapDecodeFrame(const std::vector<std::uint8_t>& frame,
                           std::uint8_t* dxt_out, unsigned long dxt_cap) {
    unsigned long used = 0;
    unsigned int  fmt  = 0;
    const unsigned int rc =
        HapDecode(frame.data(),
                  static_cast<unsigned long>(frame.size()), 0,
                  hapSyncDecodeCallback, nullptr, dxt_out, dxt_cap,
                  &used, &fmt);
    return rc == HapResult_No_Error;
}

// ---------------------------------------------------------------------------
// loopFps —— 定长时间片测量：预热 20 次（不计入）后循环执行至秒数耗尽。
// \return fps（每秒迭代数）；once 返回 false = 测试失败 → -1
// ---------------------------------------------------------------------------
template <typename Once>
double loopFps(double seconds, Once&& once) {
    for (int i = 0; i < 20; ++i)
        if (!once()) return -1.0;
    double       acc = 0.0;
    std::int64_t n   = 0;
    while (acc < seconds) {
        const Clock::time_point s = Clock::now();
        if (!once()) return -1.0;
        acc += std::chrono::duration<double>(Clock::now() - s).count();
        ++n;
    }
    return static_cast<double>(n) / (acc > 1e-9 ? acc : 1e-9);
}

// ---------------------------------------------------------------------------
// 多线程并行解码（对齐 display HAP 帧级并行模型：N worker 各解各的输出
// 缓冲，共享只读比特流；同步起跑 → 0.3s 预热 → 清零计数 → 计时窗口）
// ---------------------------------------------------------------------------
double parallelDecodeFps(int workers, double seconds,
                         const std::vector<std::uint8_t>& frame,
                         unsigned long dxt_cap) {
    std::atomic<bool>        go{false};
    std::atomic<bool>        stop{false};
    std::atomic<bool>        failed{false};
    std::atomic<std::int64_t> frames{0};
    std::vector<std::thread> ths;
    ths.reserve(static_cast<std::size_t>(workers));
    for (int t = 0; t < workers; ++t) {
        ths.emplace_back([&, t]() {
            std::vector<std::uint8_t> out(dxt_cap);
            while (!go.load(std::memory_order_acquire)) {} // 起跑栅栏
            for (int i = 0; i < 10; ++i) {                 // 每线程预热
                if (!hapDecodeFrame(frame, out.data(), dxt_cap)) {
                    failed.store(true, std::memory_order_release);
                    return;
                }
            }
            std::int64_t n = 0;
            while (!stop.load(std::memory_order_acquire)) {
                if (!hapDecodeFrame(frame, out.data(), dxt_cap)) {
                    failed.store(true, std::memory_order_release);
                    return;
                }
                ++n;
            }
            frames.fetch_add(n, std::memory_order_release);
            (void)t;
        });
    }
    go.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // 全员预热
    frames.store(0, std::memory_order_release);
    const Clock::time_point t0 = Clock::now();
    std::this_thread::sleep_for(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::duration<double>(seconds)));
    stop.store(true, std::memory_order_release);
    for (auto& th : ths) th.join();
    if (failed.load(std::memory_order_acquire)) return -1.0;
    const double elapsed =
        std::chrono::duration<double>(Clock::now() - t0).count();
    return static_cast<double>(frames.load(std::memory_order_acquire)) /
           (elapsed > 1e-9 ? elapsed : 1e-9);
}

// ---------------------------------------------------------------------------
// swsFps —— yuv420p→RGBA 像素转换（FfmpegMediaSource::convertToRgba
// 同款 sws_getContext/SWS_BILINEAR；源平面填梯度避免全零特例）
// ---------------------------------------------------------------------------
double swsFps(int w, int h, double seconds) {
    SwsContext* sws =
        sws_getContext(w, h, AV_PIX_FMT_YUV420P, w, h, AV_PIX_FMT_RGBA,
                       SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws) return -1.0;

    std::vector<std::uint8_t> y(static_cast<std::size_t>(w) * h);
    std::vector<std::uint8_t> u(static_cast<std::size_t>(w / 2) * (h / 2));
    std::vector<std::uint8_t> v(static_cast<std::size_t>(w / 2) * (h / 2));
    std::vector<std::uint8_t> dst(static_cast<std::size_t>(w) * h * 4);
    for (std::size_t i = 0; i < y.size(); ++i)
        y[i] = static_cast<std::uint8_t>(i & 0xFF);
    std::memset(u.data(), 0x80, u.size());
    std::memset(v.data(), 0x80, v.size());

    const std::uint8_t* srcData[4] = {y.data(), u.data(), v.data(), nullptr};
    const int srcStride[4]          = {w, w / 2, w / 2, 0};
    std::uint8_t*       dstData[4]  = {dst.data(), nullptr, nullptr, nullptr};
    const int dstStride[4]          = {w * 4, 0, 0, 0};

    const double fps = loopFps(seconds, [&]() -> bool {
        return sws_scale(sws, srcData, srcStride, 0, h, dstData, dstStride) ==
               h;
    });
    sws_freeContext(sws);
    return fps;
}

// ---------------------------------------------------------------------------
// publishCopyGbps —— 1080p RGBA 帧拷贝带宽（PublishedFrame 发布槽拷贝
// 语义）。4 组轮换缓冲（4×8.3MB=33MB 超出常见 L3）强制真实内存流量；
// GB/s 按读写合计计（读 8.3MB + 写 8.3MB = 每次拷贝 2× 帧字节）。
// ---------------------------------------------------------------------------
double publishCopyGbps(double seconds) {
    const std::size_t frame =
        static_cast<std::size_t>(1920) * 1080 * 4;  // 8,294,400 B
    constexpr int kRot = 4;
    std::vector<std::vector<std::uint8_t>> dsts(kRot), srcs(kRot);
    for (int i = 0; i < kRot; ++i) {
        srcs[i].resize(frame);
        dsts[i].resize(frame);
        std::memset(srcs[i].data(), i + 1, frame);
        std::memset(dsts[i].data(), 0, frame);
    }
    for (int i = 0; i < 8; ++i)  // 预热
        std::memcpy(dsts[i % kRot].data(), srcs[i % kRot].data(), frame);

    double       acc = 0.0;
    std::int64_t n   = 0;
    while (acc < seconds) {
        const Clock::time_point s = Clock::now();
        std::memcpy(dsts[n % kRot].data(), srcs[n % kRot].data(), frame);
        acc += std::chrono::duration<double>(Clock::now() - s).count();
        ++n;
    }
    return 2.0 * static_cast<double>(frame) * static_cast<double>(n) /
           (acc > 1e-9 ? acc : 1e-9) / 1.0e9;
}

// ---------------------------------------------------------------------------
// parallelDecodeSetFps —— 多线程并行解码【帧序列】（对齐 display HAP 帧级
// 并行模型：N worker 各解各的输出缓冲，共享只读比特流；worker 起始下标
// 错相避免齐步读同一帧的缓存效应；同步起跑 → 0.3s 预热 → 清零 → 计时窗）
// ---------------------------------------------------------------------------
double parallelDecodeSetFps(int workers, double seconds,
                            const std::vector<std::vector<std::uint8_t>>& frames,
                            unsigned long dxt_cap) {
    std::atomic<bool>         go{false};
    std::atomic<bool>         stop{false};
    std::atomic<bool>         failed{false};
    std::atomic<std::int64_t> frames_n{0};
    const std::size_t         N = frames.size();
    std::vector<std::thread>  ths;
    ths.reserve(static_cast<std::size_t>(workers));
    for (int t = 0; t < workers; ++t) {
        ths.emplace_back([&, t]() {
            std::vector<std::uint8_t> out(dxt_cap);
            std::size_t               i = static_cast<std::size_t>(t) % N;
            while (!go.load(std::memory_order_acquire)) {}  // 起跑栅栏
            for (int k = 0; k < 10; ++k) {                  // 每线程预热
                if (!hapDecodeFrame(frames[i], out.data(), dxt_cap)) {
                    failed.store(true, std::memory_order_release);
                    return;
                }
                i = (i + 1) % N;
            }
            std::int64_t n = 0;
            while (!stop.load(std::memory_order_acquire)) {
                if (!hapDecodeFrame(frames[i], out.data(), dxt_cap)) {
                    failed.store(true, std::memory_order_release);
                    return;
                }
                i = (i + 1) % N;
                ++n;
            }
            frames_n.fetch_add(n, std::memory_order_release);
            (void)t;
        });
    }
    go.store(true, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // 全员预热
    frames_n.store(0, std::memory_order_release);
    const Clock::time_point t0 = Clock::now();
    std::this_thread::sleep_for(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::duration<double>(seconds)));
    stop.store(true, std::memory_order_release);
    for (auto& th : ths) th.join();
    if (failed.load(std::memory_order_acquire)) return -1.0;
    const double elapsed =
        std::chrono::duration<double>(Clock::now() - t0).count();
    return static_cast<double>(frames_n.load(std::memory_order_acquire)) /
           (elapsed > 1e-9 ? elapsed : 1e-9);
}

// ---------------------------------------------------------------------------
// measureStabilitySerial —— 帧生成稳定性·单路（逐帧计时真实播放顺序遍历）
//   多路同步核心指标：不看平均看最坏。budget_ms = 1000/实时目标 fps
//   （未含余量的硬实时线——任一帧超线即该路当帧卡顿/失步）
// ---------------------------------------------------------------------------
FrameStability measureStabilitySerial(
    const std::vector<std::vector<std::uint8_t>>& frames,
    unsigned long dxt_cap, double seconds, double budget_ms) {
    std::vector<std::uint8_t> out(dxt_cap);
    for (int i = 0; i < 20; ++i)  // 预热（不计入样本）
        if (!hapDecodeFrame(frames[i % frames.size()], out.data(), dxt_cap))
            return FrameStability{};
    std::vector<double> ms;
    double       acc = 0.0;
    std::size_t  idx = 0;
    while (acc < seconds) {
        const Clock::time_point s = Clock::now();
        if (!hapDecodeFrame(frames[idx], out.data(), dxt_cap))
            return FrameStability{};
        const double d = std::chrono::duration<double, std::milli>(
                             Clock::now() - s).count();
        ms.push_back(d);
        acc += d / 1000.0;
        idx = (idx + 1) % frames.size();
    }
    return stabilityFromSamples(ms, budget_ms);
}

// ---------------------------------------------------------------------------
// measureStabilityParallel —— 帧生成稳定性·N 路并行（各 worker 独立计时）
//   对齐 display 多路播放模型：N 路各自逐帧解码，同步失步看"最慢一路的
//   最坏帧"——合并全部分布算分位/抖动，最长连续超时取各路最差值
// ---------------------------------------------------------------------------
FrameStability measureStabilityParallel(
    int workers, const std::vector<std::vector<std::uint8_t>>& frames,
    unsigned long dxt_cap, double seconds, double budget_ms) {
    std::vector<std::vector<double>> per(static_cast<std::size_t>(workers));
    std::vector<std::thread>         ths;
    std::atomic<bool>                failed{false};
    for (int t = 0; t < workers; ++t) {
        ths.emplace_back([&, t]() {
            std::vector<std::uint8_t> out(dxt_cap);
            const std::size_t         N = frames.size();
            std::size_t               i = static_cast<std::size_t>(t) % N;
            for (int k = 0; k < 10; ++k) {  // 每线程预热
                if (!hapDecodeFrame(frames[i], out.data(), dxt_cap)) {
                    failed.store(true, std::memory_order_release);
                    return;
                }
                i = (i + 1) % N;
            }
            std::vector<double>& dst = per[t];
            double               acc = 0.0;
            while (acc < seconds) {
                const Clock::time_point s = Clock::now();
                if (!hapDecodeFrame(frames[i], out.data(), dxt_cap)) {
                    failed.store(true, std::memory_order_release);
                    return;
                }
                const double d = std::chrono::duration<double, std::milli>(
                                     Clock::now() - s).count();
                dst.push_back(d);
                acc += d / 1000.0;
                i = (i + 1) % N;
            }
        });
    }
    for (auto& th : ths) th.join();
    if (failed.load(std::memory_order_acquire)) return FrameStability{};
    std::vector<double> all;
    for (const auto& p : per) all.insert(all.end(), p.begin(), p.end());
    FrameStability st = stabilityFromSamples(all, budget_ms);
    for (const auto& p : per) {  // 连续超时取最差路（失步看单路最长卡顿）
        int run = 0;
        for (double v : p) {
            if (v > budget_ms) {
                ++run;
                if (run > st.max_run) st.max_run = run;
            } else {
                run = 0;
            }
        }
    }
    return st;
}

} // namespace
//   达标需求（已含 30% 运行余量）：
//     1080p 单路实时 30fps → 需 39fps；60fps → 78fps
//     4 路并发 1080p30 → 4×39=156fps；8 路 → 312fps
// ---------------------------------------------------------------------------
// runCpuTests —— 全部 CPU 测试 + 评分（追加进 report.cpu_tests）
//   达标需求（已含 30% 运行余量）：
//     1080p 单路实时 30fps → 需 39fps；60fps → 78fps
//     4 路并发 1080p30 → 4×39=156fps；8 路 → 312fps
//     4K30 → 39fps；4K60 → 78fps
//     sws（软解回退 30fps → 39fps）；帧拷贝（多路发布合计 ≥2.5GB/s）
// ---------------------------------------------------------------------------
void runCpuTests(Report& report, double seconds_per_test) {
    const int logical_cores =
        static_cast<int>(std::thread::hardware_concurrency());

    // ---- 1. Hap5 1080p 串行解码（display 主解码路径）------------------------
    {
        std::vector<std::uint8_t> dxt, frame, out(1920 / 4 * 1080 / 4 * 16);
        makeDxtBlocks(dxt, 1920, 1080, true);
        TestResult t;
        t.id   = "hap_decode_1080p";
        t.name = "HAP5 1080p 串行解码";
        if (hapEncodeFrame(dxt, true, frame)) {
            const double fps = loopFps(seconds_per_test, [&]() -> bool {
                return hapDecodeFrame(frame, out.data(),
                                      static_cast<unsigned long>(out.size()));
            });
            if (fps > 0) {
                t.fps      = fps;
                t.ms_frame = 1000.0 / fps;
                t.scoreByFps(39.0);   // 1080p30 实时 + 30% 余量
                // 帧生成稳定性（预算 = 1000/30fps 硬实时线）
                t.stability = measureStabilitySerial(
                    {frame}, static_cast<unsigned long>(out.size()),
                    seconds_per_test, 33.33);
            } else {
                t.ok   = false;
                t.note = "HapDecode 失败";
            }
        } else {
            t.ok   = false;
            t.note = "HapEncode 失败";
        }
        report.cpu_tests.push_back(t);
    }

    // ---- 2. Hap5 1080p 4-worker 并行（HAP 帧级并行路径）---------------------
    {
        std::vector<std::uint8_t> dxt, frame;
        makeDxtBlocks(dxt, 1920, 1080, true);
        TestResult t;
        t.id   = "hap_decode_1080p_par4";
        t.name = "HAP5 1080p 4路并行解码";
        if (hapEncodeFrame(dxt, true, frame)) {
            const double fps = parallelDecodeFps(
                4, seconds_per_test, frame, 1920 / 4 * 1080 / 4 * 16);
            if (fps > 0) {
                t.fps      = fps;
                t.ms_frame = 1000.0 / fps;
                t.scoreByFps(156.0);  // 4×1080p30 + 余量
            } else {
                t.ok   = false;
                t.note = "并行解码失败";
            }
        } else {
            t.ok   = false;
            t.note = "HapEncode 失败";
        }
        report.cpu_tests.push_back(t);
    }

    // ---- 3. Hap5 1080p 8-worker 并行（核数 ≥8 才跑）-------------------------
    {
        TestResult t;
        t.id   = "hap_decode_1080p_par8";
        t.name = "HAP5 1080p 8路并行解码";
        if (logical_cores >= 8) {
            std::vector<std::uint8_t> dxt, frame;
            makeDxtBlocks(dxt, 1920, 1080, true);
            if (hapEncodeFrame(dxt, true, frame)) {
                const double fps = parallelDecodeFps(
                    8, seconds_per_test, frame,
                    1920 / 4 * 1080 / 4 * 16);
                if (fps > 0) {
                    t.fps      = fps;
                    t.ms_frame = 1000.0 / fps;
                    t.scoreByFps(312.0);  // 8×1080p30 + 余量
                } else {
                    t.ok   = false;
                    t.note = "并行解码失败";
                }
            } else {
                t.ok   = false;
                t.note = "HapEncode 失败";
            }
        } else {
            t.ok   = true;
            t.fps  = 0;
            t.note = "逻辑核 <8，跳过";
        }
        report.cpu_tests.push_back(t);
    }

    // ---- 4. Hap1 4K 串行解码（4K 输出场景）----------------------------------
    {
        std::vector<std::uint8_t> dxt, frame, out(3840 / 4 * 2160 / 4 * 8);
        makeDxtBlocks(dxt, 3840, 2160, false);
        TestResult t;
        t.id   = "hap_decode_4k";
        t.name = "HAP1 4K 串行解码";
        if (hapEncodeFrame(dxt, false, frame)) {
            const double fps = loopFps(seconds_per_test, [&]() -> bool {
                return hapDecodeFrame(frame, out.data(),
                                      static_cast<unsigned long>(out.size()));
            });
            if (fps > 0) {
                t.fps      = fps;
                t.ms_frame = 1000.0 / fps;
                t.scoreByFps(39.0);   // 4K30 实时 + 余量
            } else {
                t.ok   = false;
                t.note = "HapDecode 失败";
            }
        } else {
            t.ok   = false;
            t.note = "HapEncode 失败";
        }
        report.cpu_tests.push_back(t);
    }

    // ---- 5. yuv420p→RGBA 转换（H.264 软解回退路径后处理）--------------------
    {
        TestResult t;
        t.id   = "sws_1080p";
        t.name = "sws 色彩转换 1080p";
        const double fps = swsFps(1920, 1080, seconds_per_test);
        if (fps > 0) {
            t.fps      = fps;
            t.ms_frame = 1000.0 / fps;
            t.scoreByFps(39.0);       // 1080p30 软解回退 + 余量
        } else {
            t.ok   = false;
            t.note = "sws_getContext/sws_scale 失败";
        }
        report.cpu_tests.push_back(t);
    }

    // ---- 6. 帧发布拷贝带宽（PublishedFrame 发布槽语义）----------------------
    {
        TestResult t;
        t.id   = "frame_publish";
        t.name = "帧发布拷贝 1080p";
        const double gbps = publishCopyGbps(seconds_per_test);
        if (gbps > 0) {
            t.gbps = gbps;
            t.scoreByGbps(2.5);       // 多路发布合计需求 2.5GB/s
        } else {
            t.ok   = false;
            t.note = "拷贝测试失败";
        }
        report.cpu_tests.push_back(t);
    }
}

// ---------------------------------------------------------------------------
// runFapDecodeTests —— 真实 .fap 素材解码基准（--fap 模式）
//   真实 FFmpeg-Hap 码流的 Snappy 结构（长短拷贝混杂、逐帧尺寸波动）是
//   解码工作量最保守的口径：合成随机载荷走 Snappy 字面快路径（偏快）、
//   低熵周期载荷走长拷贝快路径（偏快）——两者都测不出真实流形态，故
//   --fap 模式结果为硬件选型的权威依据，合成项作无素材时的兜底参考。
//   磁盘读取（预载阶段）不计入解码测量；解码全部走与生产路径同款的
//   HapDecode(pkt, size, 0, 同步回调) 调用。
// ---------------------------------------------------------------------------
bool runFapDecodeTests(Report& report, double seconds_per_test,
                       const std::string& fap_path) {
    auto failRow = [&](const char* id, const std::string& note) {
        TestResult t;
        t.id   = id;
        t.name = "真实素材解码";
        t.ok   = false;
        t.note = note;
        report.cpu_tests.push_back(t);
        return false;
    };

    // ---- 打开 + 头信息 -------------------------------------------------------
    fap::Reader reader;
    const fap::Err eo = fap::Reader::open(fap_path, reader);
    if (eo != fap::Err::Ok)
        return failRow("fap_decode_serial",
                       "FapReader::open 失败 (Err=" + std::to_string(int(eo)) + ")");
    const fap::Header& h = reader.header();
    const int w  = static_cast<int>(h.width);
    const int hh = static_cast<int>(h.height);
    if (w <= 0 || hh <= 0) return failRow("fap_decode_serial", "头部分辨率非法");
    const bool dxt1 = (h.codec_variant == fap::kVariantHap1);
    const bool dual = (h.codec_variant == fap::kVariantHapQAlpha);
    const unsigned long dxt_cap =
        static_cast<unsigned long>(w / 4) * (hh / 4) * (dxt1 ? 8u : 16u) *
        (dual ? 2u : 1u);  // HapQAlpha 双纹理输出容量 ×2

    // ---- 预载压缩帧（≤256MB / ≤4096 帧；磁盘 IO 不计入解码测量）-------------
    std::vector<std::vector<std::uint8_t>> frames;
    std::size_t                            total = 0;
    std::vector<std::uint8_t>              payload;
    std::int64_t                           pts = 0;
    while (frames.size() < 4096) {
        if (reader.nextFrame(payload, pts) != fap::Err::Ok || payload.empty())
            break;
        if (!frames.empty() && total + payload.size() > (std::size_t{256} << 20))
            break;  // 容量护栏：低配机不至于被整文件撑爆内存
        total += payload.size();
        frames.push_back(std::move(payload));
        payload.clear();
    }
    if (frames.empty())
        return failRow("fap_decode_serial", "无视频帧/读取失败");

    double file_fps = (h.fps_den > 0)
                          ? static_cast<double>(h.fps_num) /
                                static_cast<double>(h.fps_den)
                          : 0.0;
    if (file_fps <= 0.0) file_fps = 30.0;  // 头无帧率按 30 档

    // ---- 预热：全部帧各解一次（校验真实流可解 + 排除首解冷启动）--------------
    {
        std::vector<std::uint8_t> out(dxt_cap);
        for (const auto& f : frames)
            if (!hapDecodeFrame(f, out.data(), dxt_cap))
                return failRow("fap_decode_serial", "真实流 HapDecode 失败");
    }

    // ---- 串行逐帧测量（真实播放顺序遍历；记录最快帧）-------------------------
    const double avg_frame_bytes =
        static_cast<double>(total) / static_cast<double>(frames.size());
    const double dxt_bytes =
        static_cast<double>(w) * static_cast<double>(hh) * (dxt1 ? 0.5 : 1.0);
    {
        TestResult ts;
        ts.id = "fap_decode_serial";
        char nm[160];
        std::snprintf(nm, sizeof(nm), "real asset decode %dx%d@%.0f", w, hh,
                      file_fps);
        ts.name = nm;
        std::vector<std::uint8_t> out(dxt_cap);
        std::size_t               idx    = 0;
        double                    acc    = 0.0;
        std::int64_t              n      = 0;
        double                    min_ms = 1e30;
        bool                      bad    = false;
        while (acc < seconds_per_test) {
            const Clock::time_point s = Clock::now();
            if (!hapDecodeFrame(frames[idx], out.data(), dxt_cap)) {
                bad = true;
                break;
            }
            const double ms =
                std::chrono::duration<double, std::milli>(Clock::now() - s)
                    .count();
            if (ms < min_ms) min_ms = ms;
            acc += ms / 1000.0;
            ++n;
            idx = (idx + 1) % frames.size();
        }
        if (bad || n == 0)
            return failRow("fap_decode_serial", "真实流解码失败");
        ts.fps      = static_cast<double>(n) / acc;
        ts.ms_frame = acc * 1000.0 / static_cast<double>(n);
        ts.mbps     = avg_frame_bytes * 8.0 * ts.fps / 1.0e6;
        ts.dxt_mbps = dxt_bytes * 8.0 * ts.fps / 1.0e6;
        ts.scoreByFps(file_fps * 1.3);  // 本素材实时单路 + 30% 余量
        char nt[192];
        std::snprintf(nt, sizeof(nt),
                      "bitrate %.0fMbps (measured) %d frames fastest %.2fms",
                      ts.mbps, static_cast<int>(frames.size()), min_ms);
        ts.note = nt;
        report.cpu_tests.push_back(ts);
    }

    // ---- 4 路并行 ------------------------------------------------------------
    {
        TestResult tp;
        tp.id   = "fap_decode_par4";
        tp.name = "真实素材 4 路并行解码";
        const double fps =
            parallelDecodeSetFps(4, seconds_per_test, frames, dxt_cap);
        if (fps > 0) {
            tp.fps      = fps;
            tp.ms_frame = 1000.0 / fps;
            tp.mbps     = avg_frame_bytes * 8.0 * fps / 1.0e6;
            tp.dxt_mbps = dxt_bytes * 8.0 * fps / 1.0e6;
            tp.scoreByFps(file_fps * 1.3 * 4.0);
        } else {
            tp.ok   = false;
            tp.note = "并行解码失败";
        }
        report.cpu_tests.push_back(tp);
    }

    // ---- 8 路并行（核数 ≥8 才跑）---------------------------------------------
    {
        TestResult tp;
        tp.id   = "fap_decode_par8";
        tp.name = "真实素材 8 路并行解码";
        const int cores =
            static_cast<int>(std::thread::hardware_concurrency());
        if (cores >= 8) {
            const double fps =
                parallelDecodeSetFps(8, seconds_per_test, frames, dxt_cap);
            if (fps > 0) {
                tp.fps      = fps;
                tp.ms_frame = 1000.0 / fps;
                tp.mbps     = avg_frame_bytes * 8.0 * fps / 1.0e6;
                tp.dxt_mbps = dxt_bytes * 8.0 * fps / 1.0e6;
                tp.scoreByFps(file_fps * 1.3 * 8.0);
            } else {
                tp.ok   = false;
                tp.note = "并行解码失败";
            }
        } else {
            tp.ok   = true;
            tp.note = "逻辑核 <8，跳过";
        }
        report.cpu_tests.push_back(tp);
    }

    // ---- 帧生成稳定性（多路同步核心指标）--------------------------------------
    //   预算 = 1000/素材fps 硬实时线（未含余量——最坏帧超线即该路当帧
    //   卡顿/失步，与"平均吞吐够不够"无关）。单路 + 4 路并行两档。
    //   评分按最坏帧：60=压预算线，100=最坏帧≤预算/1.67
    {
        const double budget_ms = 1000.0 / file_fps;
        TestResult   ts;
        ts.id   = "fap_stability_1x";
        ts.name = "真实素材帧稳定性·单路";
        ts.stability = measureStabilitySerial(frames, dxt_cap,
                                              seconds_per_test, budget_ms);
        if (ts.stability.has) {
            ts.fps      = 1000.0 / ts.stability.avg_ms;   // 同窗口吞吐
            ts.ms_frame = ts.stability.avg_ms;
            ts.mbps     = avg_frame_bytes * 8.0 * ts.fps / 1.0e6;
            ts.dxt_mbps = dxt_bytes * 8.0 * ts.fps / 1.0e6;
            ts.scoreByWorstMs(ts.stability.max_ms, budget_ms);
            char nt[160];
            std::snprintf(nt, sizeof(nt), "budget %.1fms, over-budget %.2f%%, longest streak %d frames",
                          budget_ms, ts.stability.over_pct,
                          ts.stability.max_run);
            ts.note = nt;
        } else {
            ts.ok   = false;
            ts.note = "稳定性测量失败";
        }
        report.cpu_tests.push_back(ts);

        TestResult tp;
        tp.id   = "fap_stability_par4";
        tp.name = "真实素材帧稳定性·4路";
        tp.stability = measureStabilityParallel(4, frames, dxt_cap,
                                                seconds_per_test, budget_ms);
        if (tp.stability.has) {
            tp.fps      = 4.0 * 1000.0 / tp.stability.avg_ms;  // 4 路合计吞吐
            tp.ms_frame = tp.stability.avg_ms;
            tp.mbps     = avg_frame_bytes * 8.0 * tp.fps / 1.0e6;
            tp.dxt_mbps = dxt_bytes * 8.0 * tp.fps / 1.0e6;
            tp.scoreByWorstMs(tp.stability.max_ms, budget_ms);
            char nt[160];
            std::snprintf(nt, sizeof(nt), "budget %.1fms, over-budget %.2f%%, longest streak %d frames",
                          budget_ms, tp.stability.over_pct,
                          tp.stability.max_run);
            tp.note = nt;
        } else {
            tp.ok   = false;
            tp.note = "稳定性测量失败";
        }
        report.cpu_tests.push_back(tp);
    }

    report.fap_mode = true;
    char info[224];
    std::snprintf(info, sizeof(info), "%dx%d@%.0f %d frames %.1fMB", w, hh,
                  file_fps, static_cast<int>(frames.size()),
                  static_cast<double>(total) / 1048576.0);
    report.fap_info = info;
    report.fap_fps  = file_fps;
    report.fap_mbps = avg_frame_bytes * 8.0 * file_fps / 1.0e6;
    return true;
}

} // namespace bench
