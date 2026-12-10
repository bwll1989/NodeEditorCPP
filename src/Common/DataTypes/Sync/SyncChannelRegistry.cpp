//
// Created by WuBin on 2026/12/10.
// SyncChannelRegistry 实现：weak_ptr 侧表 + 惰性过期清理。
//
#include "SyncChannelRegistry.h"

namespace NodeDataTypes {
namespace syncv2 {

SyncChannelRegistry& SyncChannelRegistry::instance()
{
    static SyncChannelRegistry registry;
    return registry;
}

ChannelHandle SyncChannelRegistry::ensure(const QString& sourceId)
{
    QMutexLocker locker(&m_mutex);
    // 惰性清理过期条目（源亡后 weak_ptr 过期，下次访问顺手回收）
    for (auto it = m_channels.begin(); it != m_channels.end();) {
        if (it.value().expired()) {
            it = m_channels.erase(it);
        } else {
            ++it;
        }
    }
    const auto it = m_channels.constFind(sourceId);
    if (it != m_channels.constEnd()) {
        if (auto existing = it.value().lock()) {
            return existing;
        }
    }
    auto channel = std::make_shared<SyncChannel>(sourceId);
    m_channels.insert(sourceId, channel);
    return channel;
}

ChannelHandle SyncChannelRegistry::resolve(const QString& sourceId)
{
    QMutexLocker locker(&m_mutex);
    const auto it = m_channels.constFind(sourceId);
    if (it == m_channels.constEnd()) {
        return nullptr;
    }
    ChannelHandle channel = it.value().lock();
    if (!channel) {
        m_channels.erase(it);   // 源侧已亡：惰性清理
    }
    return channel;
}

} // namespace syncv2
} // namespace NodeDataTypes
