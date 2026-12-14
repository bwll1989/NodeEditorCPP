#include "TimelineAudioBusRegistry.h"

namespace NodeDataTypes
{

TimelineAudioBusRegistry* TimelineAudioBusRegistry::instance()
{
    // 【leaky 单例】进程级注册表永不析构：其成员 externalSyncSource 持有
    // shared_ptr<SyncSharedState>，若正常析构会在静态析构期触发
    // ~SyncSharedState → autoBridgeErase 幽灵回调，查询可能已析构的
    // bridgeTable = c0000005（2026-12-14 退出崩溃实证，栈闭环）。
    // new 泄漏由 OS 回收。
    static TimelineAudioBusRegistry* s_instance = new TimelineAudioBusRegistry;
    return s_instance;
}

TimelineAudioBusRegistry::TimelineAudioBusRegistry() = default;

void TimelineAudioBusRegistry::registerBus(const QString& busName,
                                           std::shared_ptr<AudioTimestampRingQueue> queue)
{
    if (busName.isEmpty() || !queue) {
        return;
    }
    QMutexLocker locker(&mutex_);
    buses_[busName] = std::move(queue);
}

void TimelineAudioBusRegistry::unregisterBus(const QString& busName)
{
    QMutexLocker locker(&mutex_);
    buses_.erase(busName);
    driveModes_.erase(busName); // 驱动权登记随队列一并清（端口重建后默认 external）
}

std::shared_ptr<AudioTimestampRingQueue> TimelineAudioBusRegistry::acquire(const QString& busName) const
{
    QMutexLocker locker(&mutex_);
    const auto it = buses_.find(busName);
    return (it != buses_.end()) ? it->second : nullptr;
}

QStringList TimelineAudioBusRegistry::buses() const
{
    QMutexLocker locker(&mutex_);
    QStringList names;
    names.reserve(static_cast<int>(buses_.size()));
    for (const auto& kv : buses_) {
        names << kv.first;
    }
    return names;
}

void TimelineAudioBusRegistry::setBusDriveMode(const QString& busName,
                                               const QString& mode)
{
    if (busName.isEmpty()) {
        return;
    }
    QMutexLocker locker(&mutex_);
    if (mode == QStringLiteral("external")) {
        driveModes_.erase(busName); // 默认态不入表（未登记 = external）
    } else {
        driveModes_[busName] = mode;
    }
}

QString TimelineAudioBusRegistry::busDriveMode(const QString& busName) const
{
    QMutexLocker locker(&mutex_);
    const auto it = driveModes_.find(busName);
    return (it != driveModes_.end()) ? it->second
                                     : QStringLiteral("external");
}

// ---------------------------------------------------------------------------
// 播放态发布面（Host 写 / 节点 worker 读；免锁原子——单标量无复合不变量）
// ---------------------------------------------------------------------------
void TimelineAudioBusRegistry::setPlaybackActive(bool active)
{
    // release：保证 Host 先写的 position/playing 对读侧 acquire 可见
    playback_active_.store(active, std::memory_order_release);
}

void TimelineAudioBusRegistry::setPlaybackPlaying(bool playing)
{
    playback_playing_.store(playing, std::memory_order_release);
}

void TimelineAudioBusRegistry::setPlaybackPosition(double positionSec,
                                                   qint64 anchorFrame)
{
    // 先锚点后位置：读侧即便撕裂到中间态，误差也 ≤1 拍（外推口径自愈）
    playback_anchor_frame_.store(anchorFrame, std::memory_order_relaxed);
    playback_position_sec_.store(positionSec, std::memory_order_release);
}

bool TimelineAudioBusRegistry::playbackActive() const
{
    return playback_active_.load(std::memory_order_acquire);
}

bool TimelineAudioBusRegistry::playbackPlaying() const
{
    return playback_playing_.load(std::memory_order_acquire);
}

double TimelineAudioBusRegistry::playbackPositionSec() const
{
    return playback_position_sec_.load(std::memory_order_acquire);
}

qint64 TimelineAudioBusRegistry::playbackAnchorFrame() const
{
    return playback_anchor_frame_.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// 外部时钟发布面（节点图 SYNC 入口写 / 编辑器 Follower 读）
// ---------------------------------------------------------------------------

void TimelineAudioBusRegistry::setExternalSyncSource(
        std::shared_ptr<SyncSharedState> source)
{
    // shared_ptr 换绑原子性：mutex 保护（写侧=GUI 线程端口连线路径，读侧
    // Follower 40ms 轮询——低频，互斥开销可忽略）
    QMutexLocker locker(&mutex_);
    external_sync_ = std::move(source);
}

std::shared_ptr<SyncSharedState> TimelineAudioBusRegistry::externalSyncSource() const
{
    QMutexLocker locker(&mutex_);
    return external_sync_;
}

} // namespace NodeDataTypes
