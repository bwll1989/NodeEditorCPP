//
// Created by WuBin on 2026/12/10.
// SyncChannel 实现：锁内定序、锁外发射（信号载荷值语义，跨线程 Queued）。
//
#include "SyncChannel.h"

#include "TimestampGenerator/TimestampGenerator.hpp"

namespace NodeDataTypes {
namespace syncv2 {

void SyncChannel::registerMetaTypes()
{
    // 跨线程 Queued 信号携带自定义值类型：必须注册元类型（重复注册无害）。
    static const bool registered = [] {
        qRegisterMetaType<SyncState>("NodeDataTypes::syncv2::SyncState");
        qRegisterMetaType<SyncCommand>("NodeDataTypes::syncv2::SyncCommand");
        return true;
    }();
    Q_UNUSED(registered);
}

SyncChannel::SyncChannel(QString sourceId, QObject* parent)
    : QObject(parent)
{
    registerMetaTypes();
    QMutexLocker locker(&m_mutex);
    m_state.env.provenance = std::move(sourceId);
    m_state.active         = false;   // 未写快照前对从机不可见
}

void SyncChannel::write(SyncState next)
{
    SyncState snapshot;
    {
        QMutexLocker locker(&m_mutex);
        next.env.term = m_term;
        next.env.seq  = ++m_seq;   // 锁内定序：快照与命令共用单一计数器
        m_state       = next;
        snapshot      = m_state;
    }
    emit stateWritten(snapshot);   // 锁外发射（先状态、后命令，同一连接保序）
}

void SyncChannel::emitCommand(SyncCommand cmd)
{
    SyncCommand out;
    {
        QMutexLocker locker(&m_mutex);
        cmd.env.term = m_term;
        cmd.env.seq  = ++m_seq;
        out          = cmd;
    }
    emit commandEmitted(out);      // 锁外发射
}

void SyncChannel::setActive(bool active)
{
    SyncState snapshot;
    {
        QMutexLocker locker(&m_mutex);
        m_state.active = active;   // 失联位：不递增 seq（静默语义本身即信息）
        snapshot       = m_state;
    }
    emit stateWritten(snapshot);   // 锁外补发一次，订阅方无需轮询即可感知
}

SyncState SyncChannel::read() const
{
    QMutexLocker locker(&m_mutex);
    return m_state;
}

double SyncChannel::expectedNowSec() const
{
    const SyncState snap = read();
    auto* gen = TimestampGenerator::getInstance();
    const qint64 nowFrame = gen ? gen->getCurrentFrameCount() : snap.anchorFrameCount;
    const double intervalSec = gen ? (1.0 / gen->getFrameRate()) : 0.0;
    return snap.expectedSec(nowFrame, intervalSec);
}

} // namespace syncv2
} // namespace NodeDataTypes
