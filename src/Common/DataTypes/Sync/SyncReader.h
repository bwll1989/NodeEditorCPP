//
// Created by WuBin on 2026/12/11.
// SyncData v2 轻量读侧：主从型发生器（LTC/MTC/ArtnetTC）的同步消费原语。
//
// ============================================================================
// 【为什么不用 SyncFollowerBase】发生器消费点在生成线程（std::thread，无
// 事件循环）——基类的 QTimer 网格拍 + Queued 命令订阅架构无法投递到裸线程。
// 主从型语义（协议头分类学）=「源态即一切」（active && playing && !lost 才
// 输出，无暂停/定格/恢复概念，位置突变直接重对齐）——命令订阅与伺服律对
// 它们过重。本组件提供与 SyncFollowerBase 同口径的【无事件循环】读侧：
//   * readLive()：读快照 + 心跳静默基线刷新 + 失联判定（v3 口径：
//     !active，或播放中 seq 静默 >160ms = kSyncFailDetectMs − 采样窗）；
//   * expectedNowSec()：帧锚外推到「此刻」+ 播放中扣源申报 latencySec
//     （与 SyncFollowerBase::authoritativeNowSec 同式，可听/可见位口径）；
//   * 通道经 SyncChannelRegistry 指针键控 resolve（源首写后桥自动建通道，
//     落空下拍重试——轮询消费天然自带重试节奏，无需定时器）。
// 时间源铁律（2026-12-12 回归实证）：差值判定一律传 NodeDataTypes::
// monoNowMs()（当前单调坐标）；勿用 QElapsedTimer::msecsSinceReference
// （start 时刻冻结坐标，差值恒 0）。
// ============================================================================
#pragma once

#include "../DataTypesExport.h"
#include "SyncChannel.h"
#include "../SyncData.h"          // 失联静默窗常量（kSyncFailDetectMs − kSyncSampleBudgetMs）
#include "TimestampGenerator/TimestampGenerator.hpp"

namespace NodeDataTypes {
namespace syncv2 {

/// 静默判定窗（ms）= 失联检测声明值 − 采样预算（复用 v1 协议常量，
/// 误差预算单一来源）。与 SyncFollowerBase 同口径。
inline constexpr qint64 kSyncReaderSilenceMs =
    kSyncFailDetectMs - kSyncSampleBudgetMs;

/**
 * @brief 【主从型轻量读侧】v2 通道的无事件循环消费原语
 * 适用：生成线程/裸线程内的位置消费（LTC/MTC/ArtnetTC 发生器——每生成拍
 * 直读通道判活+外推）。与 SyncFollowerBase 的分工：后者=校准型从机
 * （QObject 订阅+命令状态机+伺服律，需事件循环）；本类=纯轮询读侧
 * （锁内同步 read，无订阅、无定时器、无线程亲和）。
 *
 * 失联判定（v3 口径，与 SyncFollowerBase::onWatchTick 同式）：
 *   lost = !active || (playing && hadSeq && nowMs − lastSeqMs > 160ms)
 * seq 前进即刷新静默基线；解绑/换通道 reset() 防旧基线误判首拍。
 */
struct SyncReader {
    ChannelHandle channel;      ///< v2 通道句柄（未绑定=nullptr=自由生成）
    quint64 lastSeq   = 0;      ///< 心跳水位（v2 env.seq）
    qint64  lastSeqMs = 0;      ///< 最近心跳到达时刻（monoNowMs 基线）
    bool    hadSeq    = false;  ///< 已见首拍（防「未见过心跳即判失联」）

    bool bound() const { return channel != nullptr; }

    /// 绑定/换通道：重置静默基线（防旧源 seq 基线把新源首拍误判失联）
    void bind(ChannelHandle ch)
    {
        channel = std::move(ch);
        lastSeq  = 0;
        lastSeqMs = 0;
        hadSeq = false;
    }

    /// 解绑（解线/换源前置清理）
    void unbind()
    {
        channel.reset();
        lastSeq = 0;
        lastSeqMs = 0;
        hadSeq = false;
    }

    /**
     * @brief 每拍读快照 + 心跳基线刷新 + 失联判定
     * @param snapOut 恒写入最新快照（失联拍调用方仍可读定格位置）
     * @param nowMonoMs 当前单调坐标（NodeDataTypes::monoNowMs()）
     * @return true=源存活（active 且未失联）；false=未绑定/失联。
     *         注意：暂停（!playing）不算失联——由调用方按需判 playing。
     */
    bool readLive(SyncState& snapOut, qint64 nowMonoMs)
    {
        if (!channel) { snapOut = SyncState{}; return false; }
        const SyncState snap = channel->read();
        snapOut = snap;
        if (snap.env.seq != lastSeq) {
            lastSeq   = snap.env.seq;
            lastSeqMs = nowMonoMs;
            hadSeq    = true;
        }
        if (!snap.active) return false;
        if (snap.playing && hadSeq
            && nowMonoMs - lastSeqMs > kSyncReaderSilenceMs) {
            return false;   // 播放中静默超窗（失联检测声明值 200ms 口径）
        }
        return true;
    }

    /// 外推「此刻」源位置（可听/可见位：播放中扣源申报管线延迟）。
    /// 与 SyncFollowerBase::authoritativeNowSec 同式（单次快照+本地外推，
    /// 无双读撕裂）；D0 正典域纯净由通道层保证，latencySec 补偿在消费端。
    static double expectedNowSec(const SyncState& snap)
    {
        auto* gen = TimestampGenerator::getInstance();
        const qint64 nowFrame = gen ? gen->getCurrentFrameCount()
                                    : snap.anchorFrameCount;
        const double intervalSec = gen ? (1.0 / gen->getFrameRate()) : 0.0;
        double now = snap.expectedSec(nowFrame, intervalSec);
        if (snap.active && snap.playing) now -= snap.env.latencySec;
        return now;
    }
};

} // namespace syncv2
} // namespace NodeDataTypes
