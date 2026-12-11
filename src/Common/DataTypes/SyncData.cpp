//
// Created by WuBin on 2026/11/09.
//
#include "SyncData.h"

#include "Sync/SyncAutoBridge.h"

using namespace NodeDataTypes;

SyncSharedState::SyncSharedState(const QString &src)
{
    state.sourceId = src;
}

SyncSharedState::~SyncSharedState()
{
    // 【v2 桥】源实例亡即清推断账目（防指针地址复用串台；随 SyncAutoBridge
    // 过渡件一起删除）。此处仅读 this 指针值，成员已半毁，
    // 钩子实现不得触碰对象成员。
    NodeDataTypes::syncv2::detail::autoBridgeErase(this);
}

void SyncSharedState::write(double positionSec, qint64 anchorFrameCount, bool playing)
{
    QString srcId;
    {
        QMutexLocker locker(&mutex);
        state.positionSec = positionSec;
        state.anchorFrameCount = anchorFrameCount;
        state.playing = playing;
        state.active = true;
        ++state.version;
        srcId = state.sourceId;
    }

    // 【v2 桥】v1 写即自动转写 v2 协议（快照 + 沿推断命令），全部 v1 源
    // 零改动覆盖（过渡件：主机侧迁 v2 原生后连钩子一起删除）。桥内严禁
    // 重入 read()/write()（v1 互斥非递归=死锁）。
    NodeDataTypes::syncv2::detail::autoBridgePublish(this, srcId,
                                                     positionSec,
                                                     anchorFrameCount, playing);
}

void SyncSharedState::setActive(bool active)
{
    {
        QMutexLocker locker(&mutex);
        state.active = active;
    }
    // 【v2 桥】失联位透传 v2 通道（订阅方免轮询感知；过渡件随桥删除）
    NodeDataTypes::syncv2::detail::autoBridgeSetActive(this, active);
}

SyncState SyncSharedState::read() const
{
    QMutexLocker locker(&mutex);
    return state;
}

SyncData::SyncData() = default;

SyncData::SyncData(std::shared_ptr<SyncSharedState> state)
    : sharedState_(std::move(state))
{
}

NodeDataType SyncData::type() const
{
    return NodeDataType{ QStringLiteral("sync"), QStringLiteral("Sync") };
}

void SyncData::setSharedState(std::shared_ptr<SyncSharedState> state)
{
    sharedState_ = std::move(state);
}

std::shared_ptr<SyncSharedState> SyncData::getSharedState() const
{
    return sharedState_;
}

bool SyncData::isConnectedToSharedState() const
{
    return sharedState_ != nullptr;
}
