#include "TimelineSyncFollower.hpp"

#include <cmath>
#include <cstdio>
#include <QDateTime>

#include "TimelinePlaybackController.hpp"   // ms::TimelinePlaybackController（命令面）
#include "../../Common/DataTypes/SyncData.h"                 // SyncSharedState（v1 快照源句柄）+ 协议常量
#include "../../Common/DataTypes/Sync/SyncChannelRegistry.h" // v2 通道解析（指针键控）
#include "../../Common/DataTypes/TimelineAudioBusRegistry.h" // 外部时钟源会合点

namespace ms {

TimelineSyncFollower::TimelineSyncFollower(TimelinePlaybackController* controller,
                                           QObject* parent)
    : QObject(parent), controller_(controller)
{
    assembleFollower();
    // 【v2 接管语义】本地走带（非 Sync 驱动）→ 脱离/回归跟随：
    // * playing=true（用户播放/空格接管）→ suspendFollowing——本地接管态
    //   committed 属主权转本地，reportEnginePosition 任意方向合法；
    // * playing=false（用户本地停）→ 按源态分象限（12-08 语义忠实映射）：
    //   源播放中（用户主动停=脱离跟随，暂停点不被外部源拖走）→ suspend；
    //   源暂停中 → resume（下拍轮询伪命令转译首见再同步——源播放中→Play
    //   伪命令跳源位，源暂停中仅重建基准等沿）。
    // Sync 驱动路径经 setSyncDriveGuard 抑制（命令回显不触发接管）。
    if (controller_) {
        connect(controller_, &TimelinePlaybackController::localTakeoverChanged,
                this, [this](bool playing) {
                    if (!follower_) return;
                    if (playing) {
                        follower_->suspendFollowing();
                        return;
                    }
                    bool srcPlaying = false;
                    if (subscribed_source_) {
                        const auto st = subscribed_source_->read();
                        srcPlaying = st.active && st.playing;
                    }
                    if (follower_->isFollowing() && srcPlaying) {
                        follower_->suspendFollowing();   // 源播放+本地停：脱离跟随
                    } else {
                        follower_->resumeFollowing();    // 回归跟随（首见再同步）
                    }
                });
        // 【v2 Clocked】引擎积分位上报：33ms tick 播放头回显=reportEngine
        // Position 挂点（committed 与面板读数同源推进）；仅播放中 emit
        // （tick 播放期运行），接管态任意方向由基类守卫处理。
        connect(controller_, &TimelinePlaybackController::playheadTickUs,
                this, [this](std::int64_t us) {
                    if (follower_ && us >= 0) {
                        follower_->reportEnginePosition(
                            static_cast<double>(us) / 1e6);
                    }
                });
    }
}

TimelineSyncFollower::~TimelineSyncFollower() {
    // v2 退订先于成员析构（通道连接先于 follower 释放）
    if (follower_) {
        follower_->detach();
    }
}

// ---------------------------------------------------------------------------
// 【v2 四命令装配】决策全在基类（SyncFollowerBase），本类只给动作
// ---------------------------------------------------------------------------
void TimelineSyncFollower::assembleFollower() {
    follower_ = std::make_unique<NodeDataTypes::syncv2::SyncFollowerAdapter>(
        NodeDataTypes::syncv2::SyncFollowerBase::Mode::Clocked);
    follower_->onPlay([this](const NodeDataTypes::syncv2::SyncCommand& cmd) {
            if (!controller_) {
                return NodeDataTypes::syncv2::expected<
                    void, NodeDataTypes::syncv2::Refusal>{};
            }
            // PLAY@us 单命令原子起播（勿 seekTo+play 两段式）；主时间轴
            // 无媒体 EOF，恒接受。guard 抑制 localTakeoverChanged（Sync
            // 驱动≠本地接管）。
            controller_->setSyncDriveGuard(true);
            controller_->playFrom(static_cast<std::int64_t>(
                std::llround(cmd.positionSec * 1e6)));
            controller_->setSyncDriveGuard(false);
            return NodeDataTypes::syncv2::expected<
                void, NodeDataTypes::syncv2::Refusal>{};
        })
        .onStop([this](const NodeDataTypes::syncv2::SyncCommand& cmd) {
            if (!controller_) return;
            controller_->setSyncDriveGuard(true);
            controller_->pause();   // 原地定格零 seek（12-09 定格语义）
            // 防御：命令权威位与本地定格位差 >1 帧才补 seekTo 对齐
            //（Stop 权威位与冻结位本应 ≤1 帧，committed 由基类对齐）
            const std::int64_t cmdUs = static_cast<std::int64_t>(
                std::llround(cmd.positionSec * 1e6));
            const std::int64_t haveUs = controller_->currentPlayheadUs();
            const std::int64_t frameUs = 1000000 / 25;   // PAL 25fps
            if (haveUs >= 0 && std::llabs(haveUs - cmdUs) > frameUs) {
                controller_->seekTo(cmdUs);
            }
            controller_->setSyncDriveGuard(false);
        })
        .onLocate([this](const NodeDataTypes::syncv2::SyncCommand& cmd) {
            if (!controller_) return;
            // 忠实对齐新位（暂停态灵敏定位；唯一无 Play 的位置突变来源）
            controller_->setSyncDriveGuard(true);
            controller_->seekTo(static_cast<std::int64_t>(
                std::llround(cmd.positionSec * 1e6)));
            controller_->setSyncDriveGuard(false);
        })
        .onCorrection([this](double errSec,
                             NodeDataTypes::syncv2::SyncFollowerBase::Correct how) {
            if (!controller_) return;
            if (how != NodeDataTypes::syncv2::SyncFollowerBase::Correct::Seek) {
                return;   // Slew/Step：不动作（会话时钟驱动走带，微步不可行；
                          // ±0.5 帧保持带内无动作）
            }
            // Seek 硬拉（基类已限频 ≥200ms）
            controller_->setSyncDriveGuard(true);
            controller_->seekTo(static_cast<std::int64_t>(std::llround(
                (follower_->committedSec() + errSec) * 1e6)));
            controller_->setSyncDriveGuard(false);
        })
        .domainFn([]() -> NodeDataTypes::syncv2::DomainMap {
            NodeDataTypes::syncv2::DomainMap dm;
            dm.framesPerSec = 25.0;   // PAL 25fps（与 TimeLineDefines 同源口径）
            dm.periodSec    = 0.0;
            dm.latencySec   = 0.0;
            return dm;
        });
}

void TimelineSyncFollower::start(int intervalMs) {
    if (!controller_ || timer_) return;
    timer_ = new QTimer(this);
    timer_->setTimerType(Qt::PreciseTimer);
    connect(timer_, &QTimer::timeout, this, &TimelineSyncFollower::poll);
    // 首拍即对齐公共网格（与六节点从机同款）
    timer_->start(static_cast<int>(NodeDataTypes::syncGridNextDelayMs(
        intervalMs, QDateTime::currentMSecsSinceEpoch())));
}

void TimelineSyncFollower::stop() {
    if (timer_) {
        timer_->stop();
        delete timer_;
        timer_ = nullptr;
    }
    if (follower_) {
        follower_->detach();
    }
    subscribed_source_.reset();
}

// ---------------------------------------------------------------------------
// 源句柄检测拍（v2）：Registry 读侧句柄变化 → resolve/attach/detach
// ---------------------------------------------------------------------------
void TimelineSyncFollower::poll() {
    if (!controller_) return;
    // 滚动重排到公共网格（拍间漂移自愈，多端同拍发现句柄变化）
    timer_->setInterval(static_cast<int>(NodeDataTypes::syncGridNextDelayMs(
        NodeDataTypes::kSyncSampleBudgetMs, QDateTime::currentMSecsSinceEpoch())));
    auto* registry = NodeDataTypes::TimelineAudioBusRegistry::instance();
    const auto source = registry->externalSyncSource();

    // 【基准语义=已成功 attach 的源】resolve 成功才记入 subscribed_source_；
    // 落空不记不短路——下一拍自动重试（源首写后 SyncAutoBridge 才在
    // SyncChannelRegistry 建通道：连线早于源首写时本拍 resolve 必落空，
    // 「先记后 resolve」会从此短路锁死，源开播后跟随永久失效——回归根因）。
    if (source == subscribed_source_) return;

    // 句柄变化：仅此时 detach 一次（resolve 落空不反复 detach，避免抖动；
    // follower 保持 detached 等待，重试收敛后再 attach）。拔线（source 为
    // 空）：跟随中在播先即时暂停定格本地不跳回（12-08 语义；本地接管态
    // 不打断），再 detach——本拍起脱离跟随（本地完全自主）。
    const bool wasFollowing = follower_ ? follower_->isFollowing() : false;
    if (follower_) follower_->detach();
    if (!source) {
        subscribed_source_.reset();
        if (wasFollowing && controller_->isPlaying()) {
            controller_->setSyncDriveGuard(true);
            controller_->pause();   // 拔线定格：原地暂停零 seek，不跳回
            controller_->setSyncDriveGuard(false);
        }
        return;
    }
    if (auto channel = NodeDataTypes::syncv2::SyncChannelRegistry::instance()
                           .resolve(source.get())) {
        subscribed_source_ = source;
        follower_->attach(channel);
    }
    // resolve 落空（源尚未 write 过，通道未建）：不记基准，下拍重试
}

} // namespace ms
