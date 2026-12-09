//
// Created by WuBin on 2026/11/09.
//
#include "SyncData.h"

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

void SyncSharedState::write(double positionSec, qint64 anchorFrameCount, bool playing)
{
    // 【协议 v3 沿事件】锁内：更新状态 + 沿检测（playing 翻转）+ 构造沿
    // 时刻精确载荷 + 拷贝订阅快照；锁外：分发（回调契约=只排队不重活，
    // 见头文件订阅注释）。锁外分发的悬垂兜底在订阅方闭包（QPointer 守卫）。
    std::vector<std::pair<quint64, SyncEdgeListener>> dispatch;
    SyncEdgeEvent ev;
    bool hasEdge = false;
    {
        QMutexLocker locker(&mutex);
        const bool wasPlaying = state.active && state.playing;
        state.positionSec = positionSec;
        state.anchorFrameCount = anchorFrameCount;
        state.playing = playing;
        state.active = true;
        ++state.version;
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
    QMutexLocker locker(&mutex);
    state.active = active;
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
