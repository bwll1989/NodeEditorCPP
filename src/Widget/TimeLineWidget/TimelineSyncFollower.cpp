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

TimelineSyncFollower::~TimelineSyncFollower() {
    // 退订先于析构（订阅表里闭包持 QPointer 守卫兜底，此处是卫生退订）
    if (subscribed_source_ && edge_listener_id_) {
        subscribed_source_->removeEdgeListener(edge_listener_id_);
    }
}

// ---------------------------------------------------------------------------
// 【协议 v3 沿事件】订阅管理与沿落地
// ---------------------------------------------------------------------------
void TimelineSyncFollower::updateEdgeSubscription(
        const std::shared_ptr<NodeDataTypes::SyncSharedState>& source) {
    if (subscribed_source_ == source) return;
    if (subscribed_source_ && edge_listener_id_) {
        subscribed_source_->removeEdgeListener(edge_listener_id_);
    }
    edge_listener_id_  = 0;
    subscribed_source_ = source;
    if (!source) return;
    // 订阅闭包（writer 线程回调）：QPointer 守卫接收者（从机亡→回调跳过，
    // write 锁外分发的悬垂兜底），随后 QueuedConnection 排队到 GUI 线程
    // 落地——回调契约「只排队不干活」（帧钟线程禁重活/禁重入 read）。
    QPointer<TimelineSyncFollower> guard(this);
    edge_listener_id_ = source->addEdgeListener(
        [guard](const NodeDataTypes::SyncEdgeEvent& ev) {
            if (!guard) return;
            QMetaObject::invokeMethod(guard, [guard, ev]() {
                guard->onSyncEdgeEvent(ev);
            }, Qt::QueuedConnection);
        });
}

void TimelineSyncFollower::onSyncEdgeEvent(NodeDataTypes::SyncEdgeEvent ev) {
    if (!controller_) return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (ev.kind == NodeDataTypes::SyncEdgeEvent::Kind::Started) {
        // 事件=权威沿：had_source_/last_playing_ 翻转后，轮询下一拍同沿
        // 自然去重（first_seen 判据用事件前基准）
        const bool firstSeen = !had_source_;
        had_source_ = true;
        handleSourceStarted(firstSeen, ev.positionSec, nowMs);
    } else {
        handleSourceStopped(nowMs);
    }
}

void TimelineSyncFollower::handleSourceStarted(bool firstSeen,
                                               double sourcePosSec,
                                               qint64 nowMs) {
    last_playing_ = true;
    over_streak_  = 0;
    // 【2026-12-09 沿后残差收敛】起播沿即开收紧窗（首见与恢复沿同理）：
    // 沿事件落地延迟 δ 期间本地播放头继续走/起播锚定链取值时差，残差
    // 单向偏离源位——200ms 动作带会把它当「常量偏移」永久豁免，逐次
    // 启停累积（实测 Audio Bus 控主 timeline 恒超前根因）。沿后 poll
    // 以 40ms 窄阈判定，连续确认拍回阈内才撤销（防单拍波动提前撤销——
    // 80/120ms 驻留实证根因），窗限 kEdgeReconfirmWindowMs 兜底。
    edge_reconfirm_pending_  = true;
    edge_reconfirm_deadline_ms_ = nowMs + kEdgeReconfirmWindowMs;
    in_band_streak_ = 0;
    if (firstSeen) {
        // 首见源即播放态：无本地定格锚可续，裸源锚对齐起播（原语义）
        controller_->playFrom(static_cast<std::int64_t>(
            std::llround(sourcePosSec * 1e6)));
        // playFrom=真 seek（全链重定位）：设恢复静默窗（解码链恢复窗）
        last_seek_ms_ = nowMs;
    } else {
        // 恢复沿=定格点直接续播（方案3+v3 事件化）：暂停沿已定格本地
        // （暂停期拖动由稳态 chase 50ms 带跟到源位），play 不 seek=
        // 起播点即显示点，恢复零跳变；与源残差（沿落地延迟 δ 继承）
        // 由沿后收紧收敛窗拉平。与 TimeLine 节点本体「起播无 seek 定格
        // 续播」范式对齐。
        // 【2026-12-09 静默语义修正】play() 非真 seek（无解码链重定位
        // 恢复窗需求）：不再设 last_seek_ms_——否则沿后 500ms 静默把
        // 收紧窗的判定全部拦掉，继承残差必然驻留（首版 80/120ms 实证）。
        // 旧值只可能来自更早的真 seek，静默早已过。
        controller_->play();
    }
    // 位置跳变沿基准重置：起播锚即新基准（防下一拍把沿后正常推进
    // 误判成跳变）
    has_src_position_      = true;
    last_src_position_sec_ = sourcePosSec;
}

void TimelineSyncFollower::handleSourceStopped(qint64 nowMs) {
    // v3 停止沿：原地 pause 零 seek——定格读数=本地最后渲染位置（构造性
    // 零跳变：播放头不动=无跳变可言；A' 拉齐 seek 退役，跨端定格互差=
    // 各端跟随残差 ≤±半帧，无 genlock 物理下限，Watchout 同）。沿事件
    // 路径 last_playing_ 恒 true（有沿才有事件）；轮询兜底路径由沿分支
    // 保证同款语义。
    if (last_playing_) {
        controller_->pause();
    }
    last_playing_     = false;
    has_src_position_ = false;
    edge_reconfirm_pending_ = false;   // 定格态无收敛对象，下次起播沿重开
    in_band_streak_   = 0;
    // 不设 last_seek_ms_：pause 非真 seek，无解码链恢复窗需求——否则
    // 快速 stop→start 会让恢复沿后的收紧判定被残留静默期拦截
    // （2026-12-09 修正：静默期只属于真 seek）。
}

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
        // 兑现造成「又抖一下」）。【2026-12-09 静默语义收窄】静默期只
        // 属于真 seek（chase 兑现/首见 playFrom/重锚 playFrom）——沿
        // 路径的 play()/pause() 不再预设 last_seek_ms_，沿后收紧窗的
        // 判定不被拦截。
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
    // 沿事件订阅随源句柄切换（连线换源/拔线→退订重订；事件=权威沿，
    // 本拍轮询兜底共享沿基准自动去重）
    updateEdgeSubscription(source);
    if (!source) {
        // 源断开（SYNC 连线拔除）：跟随休眠；若正随外部播放，先停走带。
        // 拔线定格本地不 seek（与节点端拔线分支同为 v3 原地定格语义）：
        // 本类源取自 registry 全局句柄，拔线拍已随连线清空、快照真不可得
        // （节点端是「先停机后清源」顺序、成员句柄尚在故可读定格快照）；
        // 播放头本就不动（pause 零 seek），偏差只有 ≤1 采样窗 40ms+死区，
        // 拔线为罕见操作可接受。
        if (had_source_ && last_playing_) {
            controller_->pause();
        }
        had_source_   = false;
        last_playing_ = false;
        has_src_position_ = false;
        edge_reconfirm_pending_ = false;
        over_streak_  = 0;
        return;
    }

    const NodeDataTypes::SyncState st = source->read();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    // want 与 st 同快照外推（勿二次 read：省一次锁+快照拷贝，且沿判定
    // 与位置基准严格同拍，无读间撕裂）。【v3】wantUs 消费者=稳态 chase、
    // 沿后收紧收敛窗、跳变重锚/首见起播；A' 拉齐锚（+1采样窗）随沿事件
    // 推送退役。
    auto* gen = TimestampGenerator::getInstance();
    const qint64 nowFrame =
        gen ? gen->getCurrentFrameCount() : st.anchorFrameCount;
    const double intervalSec = gen ? (1.0 / gen->getFrameRate()) : 0.0;
    const std::int64_t wantUs = static_cast<std::int64_t>(
        std::llround(st.expectedSec(nowFrame, intervalSec) * 1e6));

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
            // 跟随中源失联 → 立即原地 pause（v3：定格=本地最后渲染位置，
            // 不 seek——外推拉齐锚随沿事件推送退役；失联是物理静默、无
            // 事件可推，检测窗内多走量 ≤kSyncFailDetectMs=200ms 为协议
            // 声明误差，恢复沿由事件/轮询重锚归零）
            controller_->pause();
        }
        had_source_   = false;
        last_playing_ = false;
        has_src_position_ = false;
        edge_reconfirm_pending_ = false;
        over_streak_  = 0;
        return;
    }
    const bool first_seen = !had_source_;
    had_source_ = true;

    // ---- 播放沿转译（含首见源）——轮询兜底路径--------------------------
    // 【v3】沿主路=write() 沿事件推送（onSyncEdgeEvent）；本分支仅在事件
    // 丢失/晚加入时兜底，与事件路径共享沿基准（last_playing_）与处理函数
    // ——事件先到翻转基准后，本拍同沿自然去重。两路收敛同一幂等动作。
    if (st.playing != last_playing_) {
        if (st.playing) {
            handleSourceStarted(first_seen, st.positionSec, nowMs);
        } else {
            // 停止沿：原地 pause 零 seek（v3 语义，见 handleSourceStopped）
            handleSourceStopped(nowMs);
        }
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
        last_seek_ms_ = nowMs; // 重锚动作=真 seek，自带恢复窗
        over_streak_  = 0;
        // 重锚锚定链同样带落地延迟残差：沿后收紧收敛窗一并覆盖
        edge_reconfirm_pending_  = true;
        edge_reconfirm_deadline_ms_ = nowMs + kEdgeReconfirmWindowMs;
        in_band_streak_ = 0;
        return;
    }
    // ---- 偏差修正：沿后收紧收敛窗优先（2026-12-09，二版修正）-------------
    // 起播沿/重锚沿落地延迟 δ 的继承残差（单向 10-40ms/次，启停累积），
    // 200ms 动作带会永久豁免——沿后首窗以 40ms 窄阈判定，确认拍后一次
    // seek 拉平；**连续 kConfirmPolls 拍回阈内才撤销**（首版单拍回阈即
    // 撤销——读数波动让 80/120ms 残差任一拍落回 40 内即逃逸，实证驻留根因）；
    // 窗限 kEdgeReconfirmWindowMs 到期强制回归稳态带（常量偏移豁免语义）。
    // 静默期检查恢复生效（v2 沿路径不再预设 last_seek_ms_）：沿后窗内
    // 判定不被拦截；窗内兑现的 seek 自设静默 → 天然防风暴。
    if (edge_reconfirm_pending_ && last_playing_) {
        if (nowMs > edge_reconfirm_deadline_ms_) {
            // 窗限到：残差交还稳态动作带（常量偏移豁免），不再收
            edge_reconfirm_pending_ = false;
            in_band_streak_ = 0;
        } else if (std::llabs(wantUs - haveUs) <= kEdgeReconfirmThresholdUs) {
            over_streak_ = 0;
            // 连续 2 拍回阈内才撤销：单拍波动（读数网格化/外推量化
            // ±10-20ms）不足以证明残差收敛
            if (++in_band_streak_ >= kConfirmPolls) {
                edge_reconfirm_pending_ = false;
                in_band_streak_ = 0;
            }
            return;
        } else {
            in_band_streak_ = 0;
            chaseToIfConfirmed(wantUs, haveUs, nowMs,
                               kEdgeReconfirmThresholdUs);
            return;   // pending 保持：seek 兑现后由后续拍 in-band 确认撤销
        }
    }
    chaseToIfConfirmed(wantUs, haveUs, nowMs,
                       last_playing_ ? kPlayChaseThresholdUs
                                     : kPauseChaseThresholdUs);
}

} // namespace ms
