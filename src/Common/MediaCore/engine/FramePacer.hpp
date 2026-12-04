// ============================================================================
//  FramePacer.hpp —— 60fps present 相位对齐（§5.6 设计文档指出的最大缺口）
//
//  问题（§5.6）："present 按统一时钟的帧调度时机提交 swap，确保多端同一
//  物理时刻出帧"。若各端各自"解算完就 present"，两端的提交时刻会随机
//  分布在一个刷新周期内（S2 风险：两屏点亮差 ≈ 一个刷新周期且不稳定）。
//
//  方案（应用层 present 对齐调度）：
//    * 所有端共享同一 NTP 对齐时钟 → 把 present 时刻对齐到【共享时钟的
//      帧栅格】上：栅格点 g(i) = epoch + i * 1e6 / fps（整数微秒）；
//    * 帧序号由共享时钟直接推导：i = (now - epoch) * fps / 1e6 ——
//      无需任何端间通信，同一物理时刻各端推导出【同一帧序号】，
//      各自渲染 g(i) 时刻的画面并等待到 g(i) 才提交 swap；
//    * 残余点亮差 = NTP 对齐误差（亚毫秒）+ swap 提交耗时抖动，
//      远小于一个刷新周期（16.7ms@60fps）。
//
//  长期无累积漂移（关键）：
//    栅格点用 (i * 1_000_000) / fps 整数除法【floor 语义，与帧序号推导的
//    floor 互逆自洽】，而非 i * floor(1e6/fps) 累加——后者每帧丢 0.67us，
//    1 小时漂移 ~2.4ms。第 1000 帧栅格 = 16'666'666us（floor 精确值），
//    而非朴素累加的 16'667'000us。
//
//  时间注入：本类不做任何时钟读取（tick 注入模式，与 Runtime 一致），
//  纯数学函数全部可单测；真实等待 waitUntil 由主循环用本地时钟驱动。
// ============================================================================

#pragma once

#include <cstdint>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// CREATE_WAITABLE_TIMER_HIGH_RESOLUTION：Win10 1803+（旧 SDK 头未定义）
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#endif

namespace ms {

// ---- 高精度睡眠 helper（P1-2 2026-12-03）--------------------------------
namespace detail {

#ifdef _WIN32
/// thread_local 高分辨率 waitable timer（每线程惰性创建一次）：
/// 高分辨率标志（Win10 1803+）失败回退普通 timer（~1ms 粒度，仍优于
/// sleep 粒度抖动）；两个都失败 = 机制不可用（调用方回退 sleep_for）。
struct HighResTimer {
    HANDLE h = nullptr;
    bool   tried = false;
    ~HighResTimer() { if (h) CloseHandle(h); }
};
inline HighResTimer& highResTimer() noexcept {
    thread_local HighResTimer s;
    if (!s.tried) {
        s.tried = true;
        s.h = CreateWaitableTimerExW(nullptr, nullptr,
                                     CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                     TIMER_ALL_ACCESS);
        if (!s.h) // pre-1803：普通 timer 回退
            s.h = CreateWaitableTimerExW(nullptr, nullptr, 0,
                                         TIMER_ALL_ACCESS);
    }
    return s;
}
#endif

/// 高精度机制是否可用（首次调用触发 thread_local 惰性创建）
inline bool highResUsable() noexcept {
#ifdef _WIN32
    return highResTimer().h != nullptr;
#else
    return false;
#endif
}

/// 高分辨率定时器睡眠：睡 approximately us 微秒（精度 ~0.1ms 级，远优于
/// Sleep(1) 的 1~15ms 粒度）。非 Windows（Android NDK/Linux）恒返回
/// false——调用方回退 sleep_for（POSIX nanosleep 原生精度 ~0.1ms 够用）。
/// \return true = 高精度睡眠完成；false = 不可用，调用方自行回退。
inline bool highResSleepUs(std::int64_t us) noexcept {
#ifdef _WIN32
    HANDLE h = highResTimer().h;
    if (!h) return false;
    LARGE_INTEGER due;
    due.QuadPart = -(us * 10); // 相对到期（负值），100ns 单位
    if (!SetWaitableTimer(h, &due, 0, nullptr, nullptr, FALSE)) return false;
    WaitForSingleObject(h, INFINITE);
    return true;
#else
    (void)us;
    return false;
#endif
}

/// 自旋窗宽度（us）：等待收尾的 yield 兜底窗。高精度 timer 可用（精度
/// ~0.1ms）时收窄到 0.5ms——自旋窗从旧 2ms 收窄，播放期两条 33ms 节拍
/// 线程的自旋空转约降 75%；机制不可用（回退 sleep_for，粒度 1~15ms）
/// 保持旧 2ms 安全余量。
inline constexpr std::int64_t kSpinWindowUs   = 500;
inline constexpr std::int64_t kSpinFallbackUs = 2'000;

} // namespace detail


class FramePacer {
public:
    /// \param fps 目标帧率（60 = 60fps；<=0 退化 30）
    /// \param epoch_us 帧栅格基准时刻（对齐时钟域，us；通常取 session_start，
    ///                 使帧序号与会话时间轴对齐）
    explicit FramePacer(int fps, std::int64_t epoch_us = 0) noexcept
        : epoch_us_(epoch_us),
          fps_(fps > 0 ? fps : 30) {}

    std::int64_t epoch() const noexcept { return epoch_us_; }

    /// 帧序号 i 的栅格时刻（对齐时钟域，us）：g(i) = epoch + i*1e6/fps
    /// 整数先乘后除——任意远的帧都无累积漂移
    std::int64_t gridTimeUs(std::uint64_t frame_index) const noexcept {
        return epoch_us_ + frame_index * 1'000'000 / fps_;
    }

    /// 对齐时钟 now → 当前应渲染的帧序号
    /// 语义：now ∈ [g(i), g(i+1)) → 帧 i（栅格点恰落在 now 时属新帧）。
    /// 互逆公式推导：g(i) = floor(i*1e6/fps) <= now
    ///   ⟺ i*1e6 < (now-epoch+1)*fps ⟺ i = ((t+1)*fps - 1) / 1e6（floor 除）
    /// （不能用 floor(t*fps/1e6)：now 恰为栅格点 g(i) 时会回退到帧 i-1，
    ///   破坏与 gridTimeUs 的互逆性——同一帧各端必须解算同一时刻）
    std::uint64_t frameIndexOf(std::int64_t now_us) const noexcept {
        if (now_us < epoch_us_) return 0; // 会话开始前钳 0
        const std::int64_t t = now_us - epoch_us_;
        return static_cast<std::uint64_t>((t + 1) * fps_ - 1) / 1'000'000;
    }

    /// 对齐时钟 now → 该帧的目标会话时刻（解算用：produce 以此取帧，
    /// 各端对同一帧序号解算同一时刻 → 渲染同一画面）
    std::int64_t frameSessionTimeUs(std::int64_t now_us) const noexcept {
        return gridTimeUs(frameIndexOf(now_us)) - epoch_us_;
    }

    /// 对齐时钟 now → 下一次 present 的目标栅格时刻（本帧栅格若已过
    /// 则顺延一帧）。渲染主循环：解算当前帧 → 等待到该时刻 → present
    std::int64_t nextPresentTimeUs(std::int64_t now_us) const noexcept {
        return gridTimeUs(frameIndexOf(now_us) + 1);
    }

    /// 阻塞等待到目标时刻（真实主循环用；now_fn 返回对齐时钟 us）
    /// 策略：剩余 > 自旋窗先高精度睡眠（detail::highResSleepUs，精度
    /// ~0.1ms）让出 CPU，最后 0.5ms 自旋兜底；机制不可用时自旋窗放大到
    /// 2ms 并回退 sleep_for（规避 Windows sleep 1~15ms 粒度的系统性迟到）。
    ///
    /// 【时钟回拨防护 2026-11-16 实测校准卡死 40s】target 由主循环在本拍
    /// 开始时按对齐时钟推导（旧域），等待中 SNTP 校准写入 offset（实测
    /// -40.2s）→ 对齐时钟整段回拨 → 旧栅格点落在新时钟读数前方 |offset|
    /// 处 → 原实现按 remain 一次 sleep 到点，渲染循环冻结 |offset| 秒后
    /// "自愈"（用户实测卡死≈40s）。语义上本等待只服务"下一帧 present"
    /// （正常剩余 ≤1 帧 ≈17ms），剩余超过 100ms 即认定时钟域跳变，立即
    /// 返回——主循环下一拍按新域时钟重新推导帧号/栅格（提前 present 一
    /// 两个相位无碍，随即对齐新栅格）。时钟前拨方向 remain<0 本就立即
    /// 返回，无需防护。
    template <typename NowFn>
    void waitUntil(NowFn now, std::int64_t target_us) const {
        // 【P1-2 高精度等待 2026-12-03】自旋窗 2ms→0.5ms：高分辨率
        // waitable timer（精度 ~0.1ms）睡到剩 0.5ms 再自旋兜底——播放期
        // 渲染+解码两条 33ms 节拍线程的自旋空转合计约降 75%（~120ms/s
        // → ~30ms/s 单核）。timer 不可用回退旧 2ms 窗 + sleep_for。
        const std::int64_t spin =
            detail::highResUsable() ? detail::kSpinWindowUs
                                    : detail::kSpinFallbackUs;
        for (;;) {
            const std::int64_t remain = target_us - now();
            if (remain <= 0) return;
            if (remain > 100'000) return; // >100ms ≈ 6 帧 = 时钟域跳变
            if (remain > spin) {
                if (!detail::highResSleepUs(remain - spin))
                    std::this_thread::sleep_for(
                        std::chrono::microseconds(remain - spin));
            } else {
                std::this_thread::yield();
            }
        }
    }

private:
    std::int64_t epoch_us_; ///< 帧栅格基准（对齐时钟域）
    int          fps_;      ///< 目标帧率
};

} // namespace ms
