//
// Created by WuBin on 2026/12/10.
// SyncAutoBridge——v1 源侧 → v2 协议的自动过渡适配器（声明）。
//
// ============================================================================
// ⚠️ 过渡脚手架，单副本：所有 v1 源迁 v2 原生命令后【连同 SyncData.cpp 的
//    两个钩子调用一起整块删除】。
//
// 【下沉式桥（2026-12-10 验收修正）】桥不再由各源节点显式持有——钩子挂在
// v1 唯一写咽喉点 SyncSharedState::write()（与 setActive/析构）内，全部
// v1 源（TimeLine/Video/Audio/ArtnetTC/Universe/Curve×3…）零改动自动发布
// v2；新写 v1 源也天然覆盖。推断状态（沿基准）按源实例地址分账存放于
// 本翻译单元静态表，源实例析构钩子清账（防指针复用串台）。
//
// 职责：消费 v1 write 三参数，与该源上次基准比对推断沿，转写 v2 协议
// （快照 + 离散命令双通道）：
//   playing false→true           → Play{positionSec=恢复点}
//   playing true→false           → Stop{positionSec=权威定格位}
//   !playing 且 positionSec 变化 → Locate{新位}（S1 唯一合法来源）
//   S2 恢复位≠停止位             → 先 emitCommand(Locate) 再 emitCommand(Play)
//
// 协议序：先 channel->write(v2 快照)、后 emitCommand（同一连接内 Qt 排队
// 信号保序）。term 固定 0（桥账目生命周期=源实例生命周期）。
// 通道经 SyncChannelRegistry::ensure(源地址, label) 取/建（指针键控，
// 同类型多实例天然隔离）；从机侧 resolve(源地址) 解析同一通道。
// ============================================================================
#pragma once

#include "../DataTypesExport.h"
#include <QString>

class QMutex;

namespace NodeDataTypes {
namespace syncv2 {

namespace detail {
/// v1 写咽喉点钩子（SyncSharedState::write 尾部调用；锁外）
/// sourceKey=源 SyncSharedState 实例地址；label=v1 sourceId（provenance 用）
DATATYPES_EXPORT void autoBridgePublish(const void* sourceKey, const QString& label,
                                        double positionSec, qint64 anchorFrameCount,
                                        bool playing);
/// v1 setActive 钩子（失联位透传 v2 通道）
DATATYPES_EXPORT void autoBridgeSetActive(const void* sourceKey, bool active);
/// 源实例析构钩子：清推断账目（防地址复用串台）
DATATYPES_EXPORT void autoBridgeErase(const void* sourceKey);
} // namespace detail

} // namespace syncv2
} // namespace NodeDataTypes
