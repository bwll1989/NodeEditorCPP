//
// Created by WuBin on 2026/12/10.
// SyncData v2 通道注册表：源身份（指针键）→ SyncChannel 共享句柄的进程内侧表。
//
// ============================================================================
// 【架构裁决（2026-12-10 owner 拍板）】
//   通道注册表是【侧表】，不改 SyncData 布局：严禁给 SyncData/
//   SyncSharedState 加成员（布局变更 = 全量 ABI 重编风险，工程有
//   0xC0000374 前科）。
//
//   【指针键控（2026-12-10 验收修正）】键 = 源 SyncSharedState 实例地址
//   （const void*），而非 sourceId 字符串——v1 的 sourceId 是类型字面量
//   （"TimeLineNode"/"Curve3D"...），同类型多实例必然同串，字符串键控
//   会串台。指针身份天然唯一：同类型两个 TimeLine 节点 = 两个独立通道。
//   生命周期由 SyncSharedState 析构钩子（autoBridgeErase）显式清账，
//   weak_ptr 惰性清理仅兜底（指针地址复用前析构必先行，故无串台窗口）。
//
//   通道标签（label）仅作 provenance/诊断展示，不参与键控。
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
 * 源侧 ensure(key, label) 取/建通道；从机侧 resolve(key) 解析
 * （weak_ptr 过期自动清理）。线程安全（QMutex 保护全表）。
 */
class DATATYPES_EXPORT SyncChannelRegistry
{
public:
    static SyncChannelRegistry& instance();

    /// 源侧：取/建通道（key=源 SyncSharedState 地址，同源全图唯一）
    ChannelHandle ensure(const void* key, const QString& label);

    /// 从机侧解析：weak_ptr 过期（源已亡）自动清理并返回 nullptr
    ChannelHandle resolve(const void* key);

private:
    SyncChannelRegistry() = default;

    mutable QMutex m_mutex;
    QHash<const void*, std::weak_ptr<SyncChannel>> m_channels;
};

} // namespace syncv2
} // namespace NodeDataTypes
