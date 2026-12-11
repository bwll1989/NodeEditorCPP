//
// Created by WuBin on 2026/11/09.
// 节点间同步载体：以 TimestampGenerator 全局帧计数为唯一时间基准。
// SMPTE timecode 不进入图内——它只在边界节点做双向转换（TC→内部秒→SyncState→TC）。
//
// ============================================================================
// 【SyncData 节点间同步协议——v2 时代快照（2026-12-11 v1 从机 API 判死）】
//
// 类比：本协议 ≈ 进程内 SMPTE timecode 总线。写方=时钟源（唯一），读方=从机。
// 从机分两类（消费端分类学，v2 语义映射见 syncv2/SyncFollowerBase.h）：
//   * 校准型（≈SMPTE Chase）→ v2 Clocked/Servo：有本地时间轴（TimeLine /
//     Audio/Video Decoder / Universe / 主 Timeline TimelineSyncFollower）。
//     源停止/失联/拔线时【原地定格零 seek】（定格读数=本地最后渲染位置，
//     播放头不动=构造性零跳变，跨端定格互差=各端跟随残差 ±半帧，无
//     genlock 物理下限）；本地接管态（用户手动走带）不被打断；源播放沿=
//     重新跟随（定格点直接续播，带外才显式重定位——恢复零跳变）。
//   * 主从型（≈SMPTE Sync Lock）→ v2 Clockless：无本地时间轴（LTC/MTC/
//     ArtnetTC Generator、Curve×3）。源态即一切（active && playing && !lost
//     才输出），无暂停概念。
//
// 【v1 从机 API 已判死删除（2026-12-11，全量消费端迁 v2 完成后）】：
//   SyncEdgeEvent/addEdgeListener/removeEdgeListener（沿事件推送）、
//   SyncSharedState::expectedNowSec、SyncState::expectedSec、
//   SyncFollowGuard（沿转译+失联守卫）——从机侧唯一正典=
//   syncv2::SyncFollowerBase（Sync/ 目录，Clocked 伺服律）与 SyncReader
//   （Sync/SyncReader.h，无钟轻量读侧）。v1 遗留职责仅剩【发布侧】：本头
//   文件的 SyncSharedState 仍是 v1 源的写载体，write/setActive/析构三个
//   咽喉点内嵌 SyncAutoBridge 钩子自动转写 v2 协议（快照+沿推断命令）——
//   全部 v1 源（TimeLine/Video/Audio/ArtnetTC/Universe/Curve×3…）零改动
//   发布 v2。主机侧迁 v2 原生命令后，桥连同两处钩子调用一并整块删除
//   （Sync/SyncAutoBridge.h 顶部注释）。
//
// 状态三通道（write 载荷，桥推断依据）：
//   * playing —— 源走带态（翻转沿由桥推断为 v2 Play/Stop 命令）；
//   * active  —— 源存活位（失联 watchdog / 显式失联置 false，桥透传 v2）；
//   * version —— 心跳计数（每次 write 自增；桥转写为 v2 seq）。
//
// 误差预算（协议声明，常量单一来源，见下方 kSync* 常量；v2 基类与
// SyncReader 引用同一常量）：
//   * 采样窗义务 kSyncSampleBudgetMs=40：从机采样/伺服拍周期上限，经
//     syncGridNextDelayMs 对齐公共网格——多从机发现停止/失联时刻互差
//     <5ms；
//   * 失联检测 ≤kSyncFailDetectMs=200ms（静默判定窗 160 + 采样窗 40）。
//     静默只能事后确认（物理下限）——要求零延迟停止的源必须显式写停止位；
//   * 已知常量偏移（A3 声明）：AudioDecoder 发布口径=切片头=可听头
//     +200ms（音频缓冲 5×40ms 结构性延迟）——从机经 domain().latencySec
//     申报补偿（v2 口径：伺服基准对齐可听/可见位）。
//
// 钟域边界：外推用本进程全局帧钟——SyncData 仅限同进程节点图内传递；
// 跨机同步走 Anchor 链（MsgReAnchor），不走本协议。
// ============================================================================
//
#pragma once
#include "DataTypesExport.h"
#include "QtNodes/NodeData"
#include <QMutex>
#include <QString>
#include <chrono>
#include <memory>

using QtNodes::NodeData;
using QtNodes::NodeDataType;

namespace NodeDataTypes
{
    // ---- 协议级常量（误差预算单一来源：协议头声明与从机实现引用同一值）----
    /// 从机采样窗义务（ms）：校准型从机 watcher 周期上限。所有从机统一
    /// 40ms 并经 syncGridNextDelayMs 对齐墙钟网格——多从机发现停止/失联
    /// 的时刻收敛到同一批墙钟点，互差 <5ms，定格点一致性由此保证。
    inline constexpr qint64 kSyncSampleBudgetMs = 40;
    /// 失联检测延迟声明值（ms）= guard 静默判定窗（kSyncFailDetectMs -
    /// kSyncSampleBudgetMs = 160）+ 采样窗（40）。从机失联判定与协议头
    /// 误差声明引用同一常量，防各处独立配置导致声明漂移失效。
    inline constexpr qint64 kSyncFailDetectMs = 200;

    /// 进程级单调当前坐标（ms）：与 QElapsedTimer 同源时基（Qt 6.6+ 其内部
    /// 即 std::chrono::steady_clock，纪元进程内全局一致）。
    /// 【语义铁律 2026-12-11 回归实证】QElapsedTimer::msecsSinceReference()
    /// 返回 start() 时刻的冻结坐标（用途仅限比较两个计时器谁先启动），
    /// 不是当前时刻；elapsed()/msecsElapsed() 才是实时推进量。把冻结坐标
    /// 当"当前时刻"用于差值判定 = 差值恒 0：限频首次后永久锁死（Seek/
    /// Step 纠偏每实例仅首次生效→播放中跳转不跟随）、失联静默窗永不触发。
    /// 网格相位（syncGridNextDelayMs）需要的也是"当前绝对坐标"——所有
    /// 从机对同一单调轴取模，tick 才收敛到同一批网格点（互差 <5ms）。
    inline qint64 monoNowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    /// 网格相位对齐：返回距下一个 intervalMs 墙钟网格点（epoch 毫秒的
    /// intervalMs 整倍数）的毫秒数，用作 QTimer 下一次 interval——所有
    /// 从机 tick 因此收敛到同一批墙钟时刻（同拍发现停止/失联，多从机
    /// 定格点互差 <5ms）。距网格过近时顺延一个周期防忙等。
    /// 用法（各校准型从机 onSyncWatchTick 开头）：
    /// @code
    ///   m_syncWatcher->setInterval(static_cast<int>(syncGridNextDelayMs(
    ///       kSyncSampleBudgetMs, NodeDataTypes::monoNowMs())));
    /// @endcode
    inline qint64 syncGridNextDelayMs(qint64 intervalMs, qint64 nowEpochMs)
    {
        qint64 toGrid = intervalMs - (nowEpochMs % intervalMs);
        if (toGrid < intervalMs / 8) {
            toGrid += intervalMs;   // 距网格过近：顺延到下下个网格点
        }
        return toGrid;
    }

    /**
     * @brief 同步状态快照（值语义，线程安全读取的产物）
     * 由 SyncSharedState::read() 产生，跟随端基于它外推源此刻应处的位置。
     * 时间基准：TimestampGenerator 全局帧计数（Flow 图内唯一的同步时钟）。
     */
    struct DATATYPES_EXPORT SyncState {
        double positionSec = 0.0;     ///< 写入时刻的播放位置（秒，相对媒体/时间轴起点）
        qint64 anchorFrameCount = 0;  ///< 写入 positionSec 时对应的全局帧计数（锚点）
        bool playing = false;         ///< 时钟源是否处于播放态
        bool active = false;          ///< 时钟源是否有效（从未写入或已失效为 false）
        quint64 version = 0;          ///< 每次写入自增；桥转写为 v2 seq（从机失联检测基准）
        QString sourceId;             ///< 时钟源标识（预留多源仲裁）
    };

    /**
     * @brief 跨线程共享的同步状态（发布端写，N 个跟随端读）
     * 仿 AudioTimestampRingQueue 的共享句柄模式：端口连线传递 shared_ptr，
     * 状态数据不随端口推送流动，各端按自己的节奏轮询读取，天然支持一对多。
     */
    class DATATYPES_EXPORT SyncSharedState
    {
    public:
        SyncSharedState() = default;
        explicit SyncSharedState(const QString &sourceId);
        /**
         * @brief 【v2 桥过渡件】析构清 v2 推断账目（防指针地址复用串台）
         * 仅新增声明，无成员布局变更；v1 源全部迁 v2 原生后随桥一并还原。
         */
        ~SyncSharedState();

        /**
         * @brief 发布端写入一次快照（version 自增，active 置 true）
         * 【v1 发布咽喉】锁内更新状态，锁外经 SyncAutoBridge 钩子自动转写
         * v2 协议（快照 + 沿推断命令）——全部 v1 源零改动发布 v2。
         * @param positionSec 写入时刻的播放位置（秒）
         * @param anchorFrameCount 写入时刻对应的全局帧计数（TimestampGenerator::getCurrentFrameCount）
         * @param playing 是否处于播放态
         */
        void write(double positionSec, qint64 anchorFrameCount, bool playing);

        /**
         * @brief 源失效/恢复（不递增 version，仅影响 active）
         */
        void setActive(bool active);

        /**
         * @brief 读取状态快照（互斥保护下的值拷贝）
         * v2 时代仅剩接管语义分派使用（源态检查，如 Audio/Video Decoder、
         * Universe 的 syncTakeoverOnLocalTransport）。
         */
        SyncState read() const;

    private:
        mutable QMutex mutex;
        SyncState state;
    };

    /**
     * @brief 节点端口数据类型：Sync（节点间同步载体）
     * 发布端（AudioDecoder/VideoDecoder 主机、时间线等）持续写入共享状态，
     * 经 write 咽喉点内嵌的 SyncAutoBridge 自动转写 v2 协议；从机侧经端口
     * 连线取得同一句柄作 resolve 键（指针键控），v2 通道订阅见
     * syncv2::SyncFollowerBase::attach。
     */
    class DATATYPES_EXPORT SyncData : public NodeData
    {
    public:
        SyncData();

        explicit SyncData(std::shared_ptr<SyncSharedState> state);

        NodeDataType type() const override;

        /**
         * @brief 设置共享同步状态（用于连接建立时）
         */
        void setSharedState(std::shared_ptr<SyncSharedState> state);

        /**
         * @brief 获取共享同步状态指针
         * @return 共享状态指针，nullptr 表示未连接
         */
        std::shared_ptr<SyncSharedState> getSharedState() const;

        /**
         * @brief 检查是否已连接到共享状态
         */
        bool isConnectedToSharedState() const;

    private:
        std::shared_ptr<SyncSharedState> sharedState_;
    };
}
