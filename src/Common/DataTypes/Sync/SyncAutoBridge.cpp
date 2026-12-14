//
// Created by WuBin on 2026/12/10.
// SyncAutoBridge 实现：按源实例分账的沿推断 → v2 快照 + 命令（协议序保序）。
//
#include "SyncAutoBridge.h"

#include "SyncChannel.h"
#include "SyncChannelRegistry.h"

#include <QMutex>
#include <QMutexLocker>
#include <QHash>
#include <chrono>
#include <optional>

namespace NodeDataTypes {
namespace syncv2 {

namespace {

/// 单源推断账目（沿检测基准；按源实例地址分账，源亡即清）
struct AutoBridgeRecord {
    ChannelHandle channel;        ///< 该源的 v2 通道（强持，源亡随账目释放）
    bool   hadBasis        = false;  ///< 是否已建立基准（首包不产停止沿）
    bool   lastPlaying     = false;  ///< 沿检测基准（上次 publish 的播放态）
    double lastPositionSec = 0;      ///< !playing 期间 Locate 检测基准（S1）
    double lastStopSec     = 0;      ///< 最近停止沿定格位（S2 恢复位比较基准）
};

QMutex& bridgeMutex()
{
    // 【leaky 单例】进程级锁永不析构：静态析构期的幽灵回调（如
    // TimelineAudioBusRegistry 析构 → ~SyncSharedState → autoBridgeErase）
    // 发生顺序不可控，若锁/表先亡则在已析构对象上操作 = c0000005
    // （2026-12-14 退出崩溃实证，DataTypes+0x1348e）。new 泄漏由 OS 回收。
    static QMutex* mutex = new QMutex;
    return *mutex;
}

QHash<const void*, AutoBridgeRecord>& bridgeTable()
{
    static QHash<const void*, AutoBridgeRecord>* table =
        new QHash<const void*, AutoBridgeRecord>;
    return *table;
}

} // namespace

namespace detail {

void autoBridgePublish(const void* sourceKey, const QString& label,
                       double positionSec, qint64 anchorFrameCount, bool playing)
{
    // 账目定位：锁只护表结构增删；沿推断基准仅源自身 write 线程触碰
    //（v1 write 串行于源线程，单写者契约），不持锁全程。
    AutoBridgeRecord* rec = nullptr;
    {
        QMutexLocker locker(&bridgeMutex());
        rec = &bridgeTable()[sourceKey];
        if (!rec->channel) {
            rec->channel = SyncChannelRegistry::instance().ensure(sourceKey, label);
        }
    }
    if (!rec->channel) return;

    // ---- 沿推断（与 v1 write 的沿检测同口径，转 v2 命令语义）----
    std::optional<SyncCommand> preLocate;   // S2：恢复位≠停止位时先发
    std::optional<SyncCommand> command;
    if (playing && !rec->lastPlaying) {
        // 播放沿：恢复点=当前播放头位置；S2 恢复位≠停止位 → 先 Locate 再 Play
        if (rec->hadBasis && positionSec != rec->lastStopSec) {
            SyncCommand locate;
            locate.kind        = SyncCommand::Kind::Locate;
            locate.positionSec = positionSec;
            preLocate = locate;
        }
        SyncCommand play;
        play.kind        = SyncCommand::Kind::Play;
        play.positionSec = positionSec;
        command          = play;
    } else if (!playing && rec->lastPlaying) {
        // 停止沿：Stop{权威定格位}
        SyncCommand stop;
        stop.kind        = SyncCommand::Kind::Stop;
        stop.positionSec = positionSec;
        command          = stop;
        rec->lastStopSec = positionSec;
    } else if (!playing && rec->hadBasis && positionSec != rec->lastPositionSec) {
        // 定格期间位置变化（拖动/归零/重锚）：Locate（S1 唯一合法来源）
        SyncCommand locate;
        locate.kind        = SyncCommand::Kind::Locate;
        locate.positionSec = positionSec;
        command            = locate;
        rec->lastStopSec   = positionSec;
    }

    // ---- v2 写入：先快照（时钟指针），后命令（协议序：状态先、命令后）----
    SyncState st;
    st.positionSec      = positionSec;
    st.anchorFrameCount = anchorFrameCount;
    st.playing          = playing;
    st.active           = true;
    st.env.steadyNs     = std::chrono::steady_clock::now()
                             .time_since_epoch().count();
    st.env.provenance   = label;
    rec->channel->write(st);                   // 时钟指针（外推用，非走带指令）

    if (preLocate) {
        rec->channel->emitCommand(*preLocate); // S2：先 Locate 再 Play
    }
    if (command) {
        rec->channel->emitCommand(*command);
    }

    // ---- 推进内部基准（下次推断的比较基线）----
    rec->lastPositionSec = positionSec;
    rec->lastPlaying     = playing;
    rec->hadBasis        = true;
}

void autoBridgeSetActive(const void* sourceKey, bool active)
{
    ChannelHandle channel;
    {
        QMutexLocker locker(&bridgeMutex());
        const auto it = bridgeTable().constFind(sourceKey);
        if (it == bridgeTable().constEnd()) return;
        channel = it.value().channel;
    }
    if (channel) channel->setActive(active);
}

void autoBridgeErase(const void* sourceKey)
{
    QMutexLocker locker(&bridgeMutex());
    bridgeTable().remove(sourceKey);
}

} // namespace detail
} // namespace syncv2
} // namespace NodeDataTypes
