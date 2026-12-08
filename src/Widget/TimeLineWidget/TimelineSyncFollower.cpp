#include "TimelineSyncFollower.hpp"

#include <cmath>
#include <cstdio>
#include <QDateTime>

#include "TimelinePlaybackController.hpp"   // ms::TimelinePlaybackController（命令面）
#include "../../Common/DataTypes/TimelineAudioBusRegistry.h" // 外部时钟源会合点
#include "../../Common/DataTypes/SyncData.h"                 // SyncSharedState/SyncState
#include "../../Common/Devices/TimestampGenerator/TimestampGenerator.hpp" // 全局帧计数（want 外推时钟域）

namespace ms {

TimelineSyncFollower::TimelineSyncFollower(TimelinePlaybackController* controller,
                                           QObject* parent)
    : QObject(parent), controller_(controller) {}

void TimelineSyncFollower::start(int intervalMs) {
    if (!controller_ || timer_) return;
    timer_ = new QTimer(this);
    timer_->setTimerType(Qt::PreciseTimer);
    connect(timer_, &QTimer::timeout, this, &TimelineSyncFollower::poll);
    timer_->start(intervalMs);
}

void TimelineSyncFollower::stop() {
    if (timer_) {
        timer_->stop();
        delete timer_;
        timer_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// Chase 裁决：动作带（按走带态分级）+ 确认拍 + 静默期三闸
// ---------------------------------------------------------------------------
void TimelineSyncFollower::chaseToIfConfirmed(std::int64_t wantUs,
                                              std::int64_t haveUs,
                                              qint64 nowMs,
                                              std::int64_t thresholdUs) {
    const qint64 diff = std::llabs(wantUs - haveUs);
    if (diff <= thresholdUs) {
        over_streak_ = 0; // 回到阈值内：确认计数清零
        return;
    }
    if (nowMs - last_seek_ms_ < kSeekQuietMs) {
        // 静默期（seek 后解码链恢复窗）：期间偏差不可信（回退排空期
        // want 在新旧位置间摆动），超阈一律清零计数——静默期结束后从零
        // 重新确认，只有持续真实的偏差才纠正（防攒计数过静默期后立即
        // 兑现造成「又抖一下」）。
        over_streak_ = 0;
        return;
    }
    ++over_streak_; // 连续超阈计数（单拍毛刺到不了 kConfirmPolls）
    if (over_streak_ < kConfirmPolls) return;

    if (qEnvironmentVariableIsSet("MS_SYNC_FOLLOW_DBG")) {
        std::fprintf(stderr,
                     "sync-follow: chase seek want=%.3fs have=%.3fs "
                     "diff=%.1fms\n",
                     static_cast<double>(wantUs) / 1e6,
                     static_cast<double>(haveUs) / 1e6,
                     static_cast<double>(diff) / 1e3);
        std::fflush(stderr);
    }
    controller_->seekTo(wantUs);
    last_seek_ms_ = nowMs;
    over_streak_  = 0;
}

// ---------------------------------------------------------------------------
// 轮询拍：外部时钟快照 → Chase 转译（GUI 线程；33ms 一拍）
// ---------------------------------------------------------------------------
void TimelineSyncFollower::poll() {
    if (!controller_) return;
    auto* registry = NodeDataTypes::TimelineAudioBusRegistry::instance();
    const auto source = registry->externalSyncSource();
    if (!source) {
        // 源断开（SYNC 连线拔除）：跟随休眠；若正随外部播放，先停走带
        if (had_source_ && last_playing_) {
            controller_->pause();
        }
        had_source_   = false;
        last_playing_ = false;
        over_streak_  = 0;
        return;
    }

    const NodeDataTypes::SyncState st = source->read();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    // want 与 st 同快照外推（勿二次 read：省一次锁+快照拷贝，且沿判定
    // 与位置基准严格同拍，无读间撕裂）
    auto* gen = TimestampGenerator::getInstance();
    const qint64 nowFrame =
        gen ? gen->getCurrentFrameCount() : st.anchorFrameCount;
    const double intervalSec = gen ? (1.0 / gen->getFrameRate()) : 0.0;
    const std::int64_t wantUs = static_cast<std::int64_t>(
        std::llround(st.expectedSec(nowFrame, intervalSec) * 1e6));

    if (!st.active) {
        // 源失联（LTC/MTC 流中断，解码器 watchdog 落 active）：沿→暂停定格
        if (had_source_ && last_playing_) {
            controller_->pause();
        }
        had_source_   = false;
        last_playing_ = false;
        over_streak_  = 0;
        return;
    }
    const bool first_seen = !had_source_;
    had_source_ = true;

    // ---- 播放沿转译（含首见源）------------------------------------------
    if (st.playing != last_playing_) {
        last_playing_ = st.playing;
        over_streak_  = 0;
        if (st.playing) {
            // 起播：单命令 PLAY@want 原子起播（旧 seekTo+play 两段式是
            // 两条带未来锚点的独立广播，端上「旧暂停点先跑几帧→SEEK
            // 落地跳回」瞬态窗的根源，已废弃）
            controller_->playFrom(wantUs);
        } else if (!first_seen) {
            // 暂停：先冻结再对齐（seekTo 暂停态=纯定位+视图回显）
            controller_->pause();
            controller_->seekTo(wantUs);
        }
        last_seek_ms_ = nowMs; // 沿动作自带恢复窗
        return;
    }

    // ---- 位置/偏差修正（动作带按走带态分级，阈值见 hpp 常量注释）--------
    const std::int64_t haveUs = controller_->currentPlayheadUs();
    if (haveUs >= 0) {
        chaseToIfConfirmed(wantUs, haveUs, nowMs,
                           last_playing_ ? kPlayChaseThresholdUs
                                         : kPauseChaseThresholdUs);
    }
}

} // namespace ms
