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
    // 首拍即对齐墙钟网格（epoch 毫秒的 intervalMs 整倍数，与六节点从机
    // 同款）：与节点同批墙钟拍发现沿，此后 poll 每拍滚动重排
    timer_->start(static_cast<int>(NodeDataTypes::syncGridNextDelayMs(
        intervalMs, QDateTime::currentMSecsSinceEpoch())));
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
// 轮询拍：外部时钟快照 → Chase 转译（GUI 线程；40ms 墙钟网格一拍）
// ---------------------------------------------------------------------------
void TimelineSyncFollower::poll() {
    if (!controller_) return;
    // 滚动重排到墙钟 40ms 公共网格（六节点从机同款，kSyncSampleBudgetMs
    // 基准）——拍间漂移自愈，多端同拍发现沿的网格一致性得以维持
    timer_->setInterval(static_cast<int>(NodeDataTypes::syncGridNextDelayMs(
        NodeDataTypes::kSyncSampleBudgetMs, QDateTime::currentMSecsSinceEpoch())));
    auto* registry = NodeDataTypes::TimelineAudioBusRegistry::instance();
    const auto source = registry->externalSyncSource();
    if (!source) {
        // 源断开（SYNC 连线拔除）：跟随休眠；若正随外部播放，先停走带。
        // 拔线定格本地不拉齐（与五节点拔线分支的 A' 拉齐不同）：本类源取自
        // registry 全局句柄，拔线拍已随连线清空、快照真不可得（节点端是
        // 「先停机后清源」顺序、成员句柄尚在故可拉齐）；偏差 ≤1 采样窗
        // 40ms+死区，拔线为罕见操作可接受。
        if (had_source_ && last_playing_) {
            controller_->pause();
        }
        had_source_   = false;
        last_playing_ = false;
        has_src_position_ = false;
        over_streak_  = 0;
        return;
    }

    const NodeDataTypes::SyncState st = source->read();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    // want 与 st 同快照外推（勿二次 read：省一次锁+快照拷贝，且沿判定
    // 与位置基准严格同拍，无读间撕裂）。前置到失联检测之前：失联/暂停沿
    // 的 A' 拉齐锚同用此值（2026-12-09）。失联时快照 playing 冻结 true，
    // expectedSec 按全局帧钟继续外推≈源真实位置——勿用快照 positionSec
    // （那是 ≤160ms 静默窗的旧值，直接用会确定性跳回）。
    auto* gen = TimestampGenerator::getInstance();
    const qint64 nowFrame =
        gen ? gen->getCurrentFrameCount() : st.anchorFrameCount;
    const double intervalSec = gen ? (1.0 / gen->getFrameRate()) : 0.0;
    const std::int64_t wantUs = static_cast<std::int64_t>(
        std::llround(st.expectedSec(nowFrame, intervalSec) * 1e6));
    // A' 拉齐锚：源外推位置+1 采样窗，钳本地时间轴总长（源线长于本地线时
    // 定格本地线尾——与五节点拉齐钳制同语义：TimeLine 钳 maxFrames、
    // Audio/Video 钳媒体时长、Curve 钳 [0,1]；总长 ≤0 空线不设限）
    std::int64_t freezeUs = wantUs
        + std::int64_t(NodeDataTypes::kSyncSampleBudgetMs) * 1000;
    if (const std::int64_t totalUs = controller_->timelineLengthUs();
            totalUs > 0 && freezeUs > totalUs) {
        freezeUs = totalUs;
    }

    // ---- 心跳失联检测（2026-12-08）----------------------------------------
    // 源播放期每帧 write（version 自增）。version 静默超窗 = 源停止/断流
    // （含：LTC 信号消失且解码器 watchdog 尚未落 active 的窗口、双 timeline
    // bus 源停止后出口停写）——跟随中即时冻结，本拍起脱离跟随。不等解码器
    // watchdog 的慢路径：静默窗 kSourceSilenceMs=160ms（协议声明失联检测
    // ≤200ms = 静默窗 + 采样窗），本地多跑时长即一个静默窗。
    if (st.version != last_version_) {
        last_version_    = st.version;
        last_version_ms_ = nowMs;
    }
    if (!st.active || nowMs - last_version_ms_ > kSourceSilenceMs) {
        if (had_source_ && last_playing_) {
            // 跟随中源失联 → 立即定格+拉齐（A' 方案 2026-12-09 owner 拍板，
            // 与五节点跟随器同范式）：锚=expectedSec 按冻结快照+全局帧钟外推
            // （≈源真实位置）+1 采样窗——跟随死区保证本地驻留 ≤源+1 帧，
            // 拉齐方向恒只进不退零回跳，停机读数全链收敛同一值（旧语义
            // 「定格本地不拉齐」的跳回顾虑已被 +1 采样窗设计解除）
            controller_->pause();
            controller_->seekTo(freezeUs);
        }
        had_source_   = false;
        last_playing_ = false;
        has_src_position_ = false;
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
            if (first_seen) {
                // 首见源即播放态：无本地定格锚可续，裸源锚对齐起播（原语义）
                controller_->playFrom(wantUs);
            } else {
                // 恢复沿=定格点直接续播（方案3 2026-12-09 owner 拍板）：暂停
                // 沿已把本地定格在 A'=源定格+1采样窗（暂停期拖动由稳态
                // chase 50ms 带跟到源位），play 不 seek=起播点即显示点，
                // 恢复零跳变；与源残差 40−Δ ≤ 40ms 落在 chase 200ms 动作
                // 带内由 chase 自然保持（此前裸 wantUs 锚=从定格点回跳
                // 40−Δ，随发现延迟随机时有时无；重算 freezeUs 锚=暂停期
                // 外推漂移，均已否定）。与 TimeLine 节点本体「起播无 seek
                // 定格续播」范式对齐。
                controller_->play();
            }
            // 位置跳变沿基准重置：起播锚即新基准（防下一拍把沿后
            // 正常推进误判成跳变）
            has_src_position_      = true;
            last_src_position_sec_ = st.positionSec;
        } else if (!first_seen) {
            // 暂停沿：冻结+拉齐至源定格位置+1 采样窗（A' 方案 2026-12-09
            // owner 拍板，与五节点跟随器同范式——只进不退零回跳，停机读数
            // 全链一致；旧「定格本地」的跳回顾虑已被 +1 采样窗设计解除）。
            // 暂停沿拍 playing=false → expectedSec 返回定格位置，wantUs 即
            // 源定格锚。源暂停态的拖动跟随走下方稳态 chase 50ms 带，不经此处。
            controller_->pause();
            controller_->seekTo(freezeUs);
            has_src_position_ = false; // 暂停期不跟踪跳变（起播沿重建基准）
        }
        last_seek_ms_ = nowMs; // 沿动作自带恢复窗
        return;
    }

    // ---- 位置/偏差修正（动作带按走带态分级，阈值见 hpp 常量注释）--------
    const std::int64_t haveUs = controller_->currentPlayheadUs();
    if (haveUs < 0) return;
    // 【本地态判据 2026-12-08 语义定版】跟随器只在「源态与本地态一致」
    // 的两种组合里做偏差修正：
    //   * 源播放 + 本地播放 → 跟随（chase 200ms 动作带）；
    //   * 源暂停 + 本地暂停 → 对齐（chase 50ms，跟随源端拖动定位）。
    // 其余两象限=本地接管：
    //   * 源暂停 + 本地播放（用户空格起播）→ 定格快照不是走带指令，
    //     不拽（拽回=「空格起播跑三帧再跳回」实锤根因）；
    //   * 源播放 + 本地暂停（用户主动停）→ 脱离跟随，不拖播放头（否则
    //     暂停中的定位点被外部源拖着走，用户操作被覆盖）。
    // 回归路径：源播放沿（false→true）无条件接管；本地重新播放后 chase
    // 拉平暂停期累计偏差（源是主）。
    if (!st.playing && controller_->isPlaying()) {
        over_streak_ = 0;
        return;
    }
    if (st.playing && !controller_->isPlaying()) {
        over_streak_ = 0;
        return;
    }
    // ---- 源位置跳变沿（2026-12-08 重锚沿）--------------------------------
    // playing 位无沿的源端重锚（停止沿未被轮询观察到/停止+重启落在失联窗
    // 内 → 快照从定格点直跳新起点）在此识别：位置差超阈立即 playFrom 原子
    // 重锚，不等 chase 三闸（~550ms「先跑一段再跳回」瞬态窗的根）。级联
    // 从机解码器自身纠偏 seek 的位置跳变同样经此沿传导（上级重锚=全链
    // 立即同步，语义正确）。仅源播放+本地播放组合生效（本地暂停=脱离，
    // 回归由播放沿负责）。
    const double prev_src_sec = last_src_position_sec_;
    const bool src_jump = has_src_position_ && controller_->isPlaying()
        && std::fabs(st.positionSec - prev_src_sec) > kSourceJumpSec;
    has_src_position_      = true;
    last_src_position_sec_ = st.positionSec;
    if (src_jump) {
        if (qEnvironmentVariableIsSet("MS_SYNC_FOLLOW_DBG")) {
            std::fprintf(stderr,
                         "sync-follow: src jump %.3fs -> %.3fs, re-anchor "
                         "playFrom %.3fs\n",
                         prev_src_sec, st.positionSec,
                         static_cast<double>(wantUs) / 1e6);
            std::fflush(stderr);
        }
        // 跳变重锚=裸 wantUs（2026-12-09 实测撤回 freezeUs 锚，与起播沿同口径）
        controller_->playFrom(wantUs);
        last_seek_ms_ = nowMs; // 重锚动作自带恢复窗
        over_streak_  = 0;
        return;
    }
    chaseToIfConfirmed(wantUs, haveUs, nowMs,
                       last_playing_ ? kPlayChaseThresholdUs
                                     : kPauseChaseThresholdUs);
}

} // namespace ms
