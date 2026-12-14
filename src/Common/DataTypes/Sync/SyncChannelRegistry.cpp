//
// Created by WuBin on 2026/12/10.
// SyncChannelRegistry 实现：指针键 weak_ptr 侧表 + 惰性过期清理。
//
#include "SyncChannelRegistry.h"

namespace NodeDataTypes {
namespace syncv2 {

SyncChannelRegistry& SyncChannelRegistry::instance()
{
    // 【leaky 单例】进程级注册表永不析构：退出期 follower/源侧幽灵回调
    // （静态析构顺序不可控）仍可能 ensure/resolve，若 registry 先亡则
    // 在已析构 QHash 上查找 = c0000005。new 泄漏由 OS 回收。
    static SyncChannelRegistry* registry = new SyncChannelRegistry;
    return *registry;
}

ChannelHandle SyncChannelRegistry::ensure(const void* key, const QString& label)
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
    const auto it = m_channels.constFind(key);
    if (it != m_channels.constEnd()) {
        if (auto existing = it.value().lock()) {
            return existing;
        }
    }
    auto channel = std::make_shared<SyncChannel>(label);
    m_channels.insert(key, channel);
    return channel;
}

ChannelHandle SyncChannelRegistry::resolve(const void* key)
{
    QMutexLocker locker(&m_mutex);
    const auto it = m_channels.constFind(key);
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
