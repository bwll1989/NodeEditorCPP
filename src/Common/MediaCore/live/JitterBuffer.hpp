// ============================================================================
//  JitterBuffer —— 实时源抖动缓冲 + 虚拟媒体轴（header-only，2026-12-05）
//
//  【问题定性】跨网络源（外部 NDI 摄像机等）的帧到达节拍被 TCP 步调/解压
//  耗时打散。旧链路按"到达时刻 + 预算"打 pts，到达抖动直接烙进时间轴 →
//  display 排程一顿一顿；Spout 等本机源无网络段故不卡。治理原则（用户
//  定案 2026-12-05）：抖动无法消除，只能用缓冲匀掉，代价是固定延迟；
//  每过一段网络配一个缓冲，缓冲对全源共用一条代码路径、差异只是深度参数。
//
//  【两件套职责】
//    * MediaAxis     —— 路 C 打戳源：无可信 timecode 的到达帧，按
//      "锚定在对齐钟 + 估出帧周期逐帧推进"产出应显时刻（抖动不进 pts；
//      丢帧跳格 + PLL 伺服 + 偏差超窗重锚）。打戳发生在可变帧上
//      （LiveFramePtr 是 const 快照，戳必须在入 ring 前打完）。
//    * JitterBuffer  —— 纯释放门：pts 已定稿的帧入队，"now ≥ pts − lead"
//      才放行（lead = 下游传输预算：编码+组播+解码——保证帧比 pts 提前
//      lead 到达 display，段 B 抖动仍由 display 端蓄水消化。两段网络各配
//      一个缓冲，互不替代，2026-12-05 定案）。蓄水深度 D 不在本类——
//      它已折进 pts（打戳端 +D），队列长度自平衡。
//
//  【线程契约】push/pump/clear 单线程（ingest 接收线程）——无锁。
//  【直通语义】IngestBase 在 depth=0 时不创建 ring，presentFrame 直发：
//  代码路径唯一，行为差异只是参数（Spout/WGC/Camera 首期深度 0 = 零行为
//  变化；后续调参只改子类构造期的深度常数）。
// ============================================================================

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <utility>

#include "live/LiveFrame.hpp"

namespace ms {

// ---------------------------------------------------------------------------
// 释放提前量默认值：帧在 pts−lead 时刻离开 ring，留给编码+组播+解码的
// 传输预算。必须 ≥ display 端到 pts 的实际余量，否则 display 缓冲吃不到
// 早到帧、段 B 抖动裸奔（2026-12-05 联调项——与 display target_latency 配平）
// ---------------------------------------------------------------------------
inline constexpr std::int64_t kDefaultJitterLeadUs = 50'000;

// ---------------------------------------------------------------------------
// MediaAxis —— 虚拟媒体轴（路 C 打戳源）
//
// 数学：轴锚定在 SNTP 对齐钟（首帧到达 + base_offset），此后匀速推进：
//    pts_n = pts_{n-1} + period + e_n/16
//    e_n = （arrival_n + base_offset） − pts_n tentative   —— 累计相位误差
// period = 到达间隔滑动中位数（抗突刺）再过 EMA（α=1/4，抗窗内样本换血）。
// 到达抖动只以 (抖动Δ)/16 的量级漏入输出间隔（实测 <1ms），不进轴。
//
// 丢帧恢复（相位伺服，替代首版“跳格”——跳格判据与抖动耦合，2026-12-05
// 实测误判）：丢 k 帧时 e 累积 k×period，伺服以 e/16 每帧拉回，约
// 16×ln(k×period/eε) 帧平滑收敛（60fps 丢 1 帧 ≈ 0.3s 追平），无跳变。
//
// 护栏重锚：e 超 ±250ms（源切帧率瞬变/长期漂移极端态）整轴平移重锚，
// 防永久漂移；重锚计数供诊断。
// ---------------------------------------------------------------------------
class MediaAxis {
public:
    /// 重置（连接建立/重连时调用）。base_offset_us = schedule_delay +
    /// 蓄水深度 D——首帧 pts = 首帧到达 + 该值，此后逐帧推进。
    void reset(std::int64_t base_offset_us) noexcept {
        base_offset_ = base_offset_us;
        anchored_    = false;
        head_        = 0;
        ndeltas_     = 0;
        period_smooth_ = 0;
        reanchors_   = 0;
    }

    /// 为到达序下一帧产出 pts（arrival_us = 本帧对齐钟到达时刻）
    std::int64_t stamp(std::int64_t arrival_us) {
        if (!anchored_) { // 首帧：起锚（对齐钟 + 全预算）
            anchored_     = true;
            last_arrival_ = arrival_us;
            last_pts_     = arrival_us + base_offset_;
            return last_pts_;
        }
        std::int64_t dt = arrival_us - last_arrival_;
        if (dt <= 0) dt = 1; // 乱序防御（保序通道下不现，防御性兜底）
        pushDelta(dt);

        // 槽宽 = 中位数再过 EMA 平滑（α=1/4）：裸中位数逐帧取值仍有
        // ±1~2ms 自身抖动（窗内样本换血），会透传进输出间隔——EMA 把
        // 槽宽变成慢变量
        const std::int64_t period_raw = periodEstimate(dt);
        if (period_smooth_ == 0) period_smooth_ = period_raw;
        else period_smooth_ += (period_raw - period_smooth_) / 4;

        // 匀速推进 + 相位伺服：e = 应到相位 − 推算相位，取 1/16 拉回。
        // 周期偏差/丢帧滞后/时钟漂移全部汇入 e 平滑收敛（跳格判据已被
        // 实测淘汰——与到达抖动耦合会误踢轴）；抖动贡献被 1/16 衰减。
        std::int64_t pts = last_pts_ + period_smooth_;
        pts += ((arrival_us + base_offset_) - pts) / 16;

        // 护栏重锚：推算轴偏离“到达+offset”超窗（源切帧率/长期漂移极端态）
        if (pts > arrival_us + base_offset_ + kReanchorUs ||
            pts < arrival_us + base_offset_ - kReanchorUs) {
            pts = arrival_us + base_offset_;
            ++reanchors_;
            ndeltas_ = 0;      // 旧周期样本作废（源节拍已变）
            period_smooth_ = 0;
        }
        if (pts <= last_pts_) pts = last_pts_ + 1; // 单调护栏
        last_pts_     = pts;
        last_arrival_ = arrival_us;
        return pts;
    }

    std::uint64_t reanchors() const noexcept { return reanchors_; }

private:
    static constexpr int         kDeltas     = 9;        ///< 中位数窗（奇数）
    static constexpr std::int64_t kReanchorUs = 250'000;  ///< 重锚阈值

    void pushDelta(std::int64_t dt) noexcept {
        deltas_[head_] = dt;
        head_ = (head_ + 1) % kDeltas;
        if (ndeltas_ < kDeltas) ++ndeltas_;
    }

    /// 滑动中位数（样本 < 3 时退回最近 dt——首几拍无统计意义）
    std::int64_t periodEstimate(std::int64_t fallback) const {
        if (ndeltas_ < 3) return fallback;
        std::array<std::int64_t, kDeltas> tmp{};
        for (int i = 0; i < ndeltas_; ++i) tmp[i] = deltas_[i];
        std::sort(tmp.begin(), tmp.begin() + ndeltas_);
        return tmp[ndeltas_ / 2];
    }

    std::int64_t              base_offset_  = 0;
    bool                      anchored_     = false;
    std::int64_t              last_pts_     = 0;
    std::int64_t              last_arrival_ = 0;
    std::array<std::int64_t, kDeltas> deltas_{};
    int                       head_         = 0;
    int                       ndeltas_      = 0;
    std::int64_t              period_smooth_ = 0; ///< 槽宽 EMA 平滑值
    std::uint64_t             reanchors_    = 0;
};

// ---------------------------------------------------------------------------
// JitterBuffer —— 纯释放门（单线程；pts 已定稿的帧按 "now ≥ pts−lead" 放行）
// ---------------------------------------------------------------------------
class JitterBuffer {
public:
    using Emitter = std::function<void(const LiveFramePtr&)>;

    /// \param emit    放行出口（同步调用；接收线程）
    /// \param lead_us 释放提前量（下游传输预算；见 kDefaultJitterLeadUs）
    JitterBuffer(Emitter emit, std::int64_t lead_us)
        : emit_(std::move(emit)), lead_us_(lead_us) {}

    /// 入队（pts 已由打戳端定稿；队列按到达序 = pts 升序，单调性由打戳端保证）
    void push(LiveFramePtr f) {
        if (!f) return;
        if (q_.size() >= kMaxQueued) { // 溢出护栏：源停帧后恢复的积压
            q_.pop_front();            // 丢最老保最新（live 恒最新帧语义）
            ++dropped_;
        }
        q_.push_back(std::move(f));
    }

    /// 释放到期帧（recvLoop 每拍调用——空闲拍也要调，否则源停帧后再恢复
    /// 前的到期帧无人放行）
    void pump(std::int64_t now_us) {
        while (!q_.empty() && now_us >= q_.front()->pts_us - lead_us_) {
            emit_(q_.front());
            q_.pop_front();
        }
    }

    void          clear()  noexcept { q_.clear(); }
    std::size_t   queued() const noexcept { return q_.size(); }
    std::uint64_t dropped() const noexcept { return dropped_; }

private:
    static constexpr std::size_t kMaxQueued = 64; ///< ≈1s@60fps 溢出上限

    Emitter                  emit_;
    std::int64_t             lead_us_;
    std::deque<LiveFramePtr> q_;
    std::uint64_t            dropped_ = 0;
};

} // namespace ms
