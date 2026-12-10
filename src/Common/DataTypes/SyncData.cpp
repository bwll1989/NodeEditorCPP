//
// Created by WuBin on 2026/11/09.
//
#include "SyncData.h"

#include "Sync/SyncAutoBridge.h"

#include <vector>

#include "TimestampGenerator/TimestampGenerator.hpp"

using namespace NodeDataTypes;

double SyncState::expectedSec(qint64 nowFrameCount, double frameIntervalSec) const
{
    // 暂停/无效/帧间隔非法时不外推，返回定格位置
    if (!active || !playing || frameIntervalSec <= 0.0) {
        return positionSec;
    }
    return positionSec + double(nowFrameCount - anchorFrameCount) * frameIntervalSec;
}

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
    // 【协议 v3 沿事件】锁内：更新状态 + 沿检测（playing 翻转）+ 构造沿
    // 时刻精确载荷 + 拷贝订阅快照；锁外：分发（回调契约=只排队不重活，
    // 见头文件订阅注释）。锁外分发的悬垂兜底在订阅方闭包（QPointer 守卫）。
    std::vector<std::pair<quint64, SyncEdgeListener>> dispatch;
    SyncEdgeEvent ev;
    bool hasEdge = false;
    QString srcId;
    {
        QMutexLocker locker(&mutex);
        const bool wasPlaying = state.active && state.playing;
        state.positionSec = positionSec;
        state.anchorFrameCount = anchorFrameCount;
        state.playing = playing;
        state.active = true;
        ++state.version;
        srcId = state.sourceId;
        if (wasPlaying != playing) {
            ev.kind             = playing ? SyncEdgeEvent::Kind::Started
                                   : SyncEdgeEvent::Kind::Stopped;
            ev.positionSec      = positionSec;       // 沿时刻精确快照（锁内同拍）
            ev.anchorFrameCount = anchorFrameCount;
            ev.version          = state.version;
            ev.sourceId         = state.sourceId;
            hasEdge = true;
        }
    }
    if (hasEdge) {
        {
            QMutexLocker llocker(&listenerMutex);
            dispatch.reserve(edgeListeners.size());
            for (const auto &it : edgeListeners) {
                if (it.second) dispatch.emplace_back(it.first, it.second);
            }
        }
        for (const auto &d : dispatch) {
            d.second(ev);   // 锁外调用：回调内部只允许排队转发
        }
    }

    // 【v2 桥】v1 写即自动转写 v2 协议（快照 + 沿推断命令），全部 v1 源
    // 零改动覆盖（过渡件：v1 源迁 v2 原生后连钩子一起删除）。桥内严禁
    // 重入 read()/write()（v1 互斥非递归=死锁）。
    NodeDataTypes::syncv2::detail::autoBridgePublish(this, srcId,
                                                     positionSec,
                                                     anchorFrameCount, playing);
}

quint64 SyncSharedState::addEdgeListener(SyncEdgeListener listener)
{
    if (!listener) return 0;
    QMutexLocker locker(&listenerMutex);
    const quint64 id = nextEdgeListenerId++;
    edgeListeners.emplace(id, std::move(listener));
    return id;
}

void SyncSharedState::removeEdgeListener(quint64 id)
{
    QMutexLocker locker(&listenerMutex);
    edgeListeners.erase(id);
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

double SyncSharedState::expectedNowSec() const
{
    const SyncState snap = read();
    auto *gen = TimestampGenerator::getInstance();
    const qint64 nowFrame = gen ? gen->getCurrentFrameCount() : snap.anchorFrameCount;
    const double intervalSec = gen ? (1.0 / gen->getFrameRate()) : 0.0;
    return snap.expectedSec(nowFrame, intervalSec);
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
