//
// Created by WuBin on 2026/12/10.
// SyncData v2 通道注册表：sourceId → SyncChannel 共享句柄的进程内侧表。
//
// ============================================================================
// 【架构裁决（2026-12-10 owner 拍板）】
//   通道注册表是【侧表】，不改 SyncData 布局：严禁给 SyncData/
//   SyncSharedState 加成员（布局变更 = 全量 ABI 重编风险，工程有
//   0xC0000374 前科）。从机侧解析依据 = v1 快照现成的
//   SyncState::sourceId（SyncData.h:117）——v1 源经 SyncV1Bridge 发布时
//   ensure(sourceId) 建通道，从机收到 v1 SyncData 后 resolve(sourceId)
//   取同一通道 attach。
//
//   生命周期：通道由 ensure/resolve 的 lock() 持强引用，表内只存
//   weak_ptr——源侧桥销毁后通道自动过期，resolve 返回 nullptr，
//   过期条目在下次访问时惰性清理。
// ============================================================================
#pragma once

#include "../DataTypesExport.h"
#include "SyncChannel.h"
#include <QHash>
#include <QMutex>
#include <QString>
#include <memory>

namespace NodeDataTypes {
namespace syncv2 {

/**
 * @brief v2 通道注册表（进程内单例，跨 DLL 共享）
 * 源侧 ensure(sourceId) 取/建通道；从机侧 resolve(sourceId) 解析
 * （weak_ptr 过期自动清理）。线程安全（QMutex 保护全表）。
 */
class DATATYPES_EXPORT SyncChannelRegistry
{
public:
    static SyncChannelRegistry& instance();

    /// 源侧：取/建通道（不存在则创建；已存在返回现有通道——同一源全图唯一）
    ChannelHandle ensure(const QString& sourceId);

    /// 从机侧解析：weak_ptr 过期（源已亡）自动清理并返回 nullptr
    ChannelHandle resolve(const QString& sourceId);

private:
    SyncChannelRegistry() = default;

    mutable QMutex m_mutex;
    QHash<QString, std::weak_ptr<SyncChannel>> m_channels;
};

} // namespace syncv2
} // namespace NodeDataTypes
