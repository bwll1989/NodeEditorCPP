//
// Created by WuBin on 2026/12/10.
// SyncV1Bridge——v1 源侧 → v2 协议的过渡适配器（声明）。
//
// ============================================================================
// ⚠️ 过渡脚手架，单副本：所有 v1 源迁 v2 原生命令后【整文件删除】。
//
// 职责：消费 v1 SyncSharedState 的状态写（write 三参数），与内部上次
// 基准比对推断沿，转写 v2 协议（快照 + 离散命令双通道）：
//   playing false→true           → Play{positionSec=恢复点}
//   playing true→false           → Stop{positionSec=权威定格位}
//   !playing 且 positionSec 变化 → Locate{新位}（S1 唯一合法来源）
//   S2 恢复位≠停止位             → 先 emitCommand(Locate) 再 emitCommand(Play)
//
// 协议序：锁外先 channel->write(v2 快照)、后 emitCommand（同一连接内
// Qt 排队信号保序）。term 固定 0（桥生命周期=源会话）。
// 通道经 SyncChannelRegistry::ensure(sourceId) 取/建（sourceId 沿用 v1
// 现有标识）；从机侧经 resolve(sourceId) 解析同一通道。
// ============================================================================
#pragma once

#include "../DataTypesExport.h"
#include "SyncChannel.h"
#include "SyncChannelRegistry.h"
#include <QString>
#include <chrono>
#include <memory>
#include <optional>

namespace NodeDataTypes {
namespace syncv2 {

class DATATYPES_EXPORT SyncV1Bridge
{
public:
    /// 创建桥并确保通道注册（sourceId = v1 源标识，沿用 v1 现有标识）
    explicit SyncV1Bridge(QString sourceId);

    /// v1 源状态写入（v1 write 咽喉点后追加调用；桥内推断沿，写 v2）
    void publish(double positionSec, qint64 anchorFrameCount, bool playing);

    ChannelHandle  channel() const { return m_channel; }
    const QString& sourceId() const { return m_sourceId; }

private:
    QString       m_sourceId;
    ChannelHandle m_channel;
    bool   m_lastPlaying     = false;  ///< 沿检测基准（上次 publish 的播放态）
    bool   m_hadBasis        = false;  ///< 是否已建立基准（首包不产停止沿）
    double m_lastPositionSec = 0;      ///< !playing 期间 Locate 检测基准（S1）
    double m_lastStopSec     = 0;      ///< 最近停止沿定格位（S2 恢复位比较基准）
};

} // namespace syncv2
} // namespace NodeDataTypes
