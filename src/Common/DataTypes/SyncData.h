//
// Created by WuBin on 2026/11/09.
// 节点间同步载体：以 TimestampGenerator 全局帧计数为唯一时间基准。
// SMPTE timecode 不进入图内——它只在边界节点做双向转换（TC→内部秒→SyncState→TC）。
//
// ============================================================================
// 【SyncData 节点间同步协议语义 v3（2026-12-09 owner 拍板：沿事件推送）】
//
// 类比：本协议 ≈ 进程内 SMPTE timecode 总线（沿分发=Watchout 命令推送型）。
// 写方=时钟源（唯一），读方=从机。从机分两类（消费端分类学）：
//   * 校准型（≈SMPTE Chase）：有本地时间轴（TimeLine / Audio / Video
//     Decoder / Universe / Curve×3 / TimelineSyncFollower）。sync 存在且
//     playing 时以它校准本地推进；源停止/失联/拔线时【原地定格零 seek】
//     （v3：定格读数=本地最后渲染位置，播放头不动=构造性零跳变——A' 未来
//     锚拉齐退役，跨端定格互差=各端跟随残差 ±半帧，无 genlock 物理下限）；
//     本地接管态（用户手动走带）不被打断；源播放沿=无条件重新接管（定格
//     点直接续播，带外才显式重定位——恢复零跳变）。
//   * 主从型（≈SMPTE Sync Lock）：无本地时间轴（LTC/MTC/ArtnetTC
//     Generator）。源态即一切（active && playing && !lost 才输出），
//     无暂停概念。
//
// 状态三通道：
//   * playing —— 源走带态（显式沿信号，v3 起翻转沿同步推送）；
//   * active  —— 源存活位（失联 watchdog / 显式失联置 false）；
//   * version —— 心跳计数（每次 write 自增；静默=疑似断流）。
//
// 沿推断模型（v3）：沿=write() 内 playing 翻转检测，锁内构造沿时刻精确
// 载荷（SyncEdgeEvent）锁外推送——从机双通道：事件=权威沿（µs~ms 级），
// 轮询降级为兜底（沿基准共享，事件先到则同沿自动去重）。采样盲区（快速
// 停止+重启同落一拍）由位置跳变沿兜底；断流无沿由静默检测兜底（失联沿
// 保留轮询判定——物理静默无事件可推）；拔线不事件化（连线清空调用点
// 直接可见，从机拔线分支同步零延迟）。
//
// 校准型从机事件表（沿事件与轮询兜底共用同一幂等动作）：
//   StartEdge —— 恢复即同步：带内直接起播（定格点续播，零 seek 零跳变；
//                首挂/源跳位超带才显式重定位到裸源位置）；
//   StopEdge  —— 原地 pause 零 seek（定格=本地最后渲染位，无锚运算）；
//   Lost      —— 跟随中原地 pause（断流多走量 ≤静默窗 160ms 为协议声明
//                误差）；本地接管态不打断本地播放；
//   None      —— 稳态：接管象限自判（源态与本地态不一致=本地意志优先）；
//                播放跟随中位置纠偏（裸源外推为目标，>1 帧才动，本地钟权威）。
//
// 误差预算（协议声明，常量单一来源，见下方 kSync* 常量）：
//   * 采样窗义务 kSyncSampleBudgetMs=40：校准型从机 watcher（兜底）周期
//     上限，且经 syncGridNextDelayMs 对齐墙钟网格——事件丢失时的兜底
//     发现时刻互差 <5ms；
//   * 显式停止沿：事件推送直达（write 线程同步分发，µs~ms 级）；轮询
//     兜底检测 ≤40ms（源 write(playing=false) → 从机下一采样拍）；
//   * 失联检测 ≤kSyncFailDetectMs=200ms（静默判定窗 160 + 采样窗 40）。
//     静默只能事后确认（物理下限）——要求零延迟停止的源必须显式写停止位；
//   * 多从机定格点差异：停止/失联/拔线沿统一原地定格（零 seek）——定格
//     互差=各端跟随残差（≤纠偏死区，±半帧物理下限），发现延迟 δ 与锚
//     补偿退出定格值（构造性一致，事件同源同载荷）；
//   * 已知常量偏移（A3 声明）：AudioDecoder 发布口径=切片头=可听头
//     +200ms（音频缓冲 5×40ms 结构性延迟）——从机画面恒定超前可听
//     声音 200ms，与 SMPTE 固定链路延迟同类，接受不补偿（owner 拍板：
//     类比 SMPTE timecode，固定延迟可被接受）。
//
// 钟域边界：expectedSec 外推用本进程全局帧钟——SyncData 仅限同进程节点
// 图内传递；跨机同步走 Anchor 链（MsgReAnchor），不走本协议。
// ============================================================================
//
#pragma once
#include "DataTypesExport.h"
#include "QtNodes/NodeData"
#include <QMutex>
#include <QString>
#include <QDateTime>
#include <chrono>
#include <functional>
#include <map>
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
        quint64 version = 0;          ///< 每次写入自增；跟随端用于心跳/失联检测
        QString sourceId;             ///< 时钟源标识（预留多源仲裁）

        /**
         * @brief 外推当前时刻源应处的位置
         * playing 且有效时按全局帧计数差外推；暂停/无效时返回定格位置。
         * @param nowFrameCount 当前全局帧计数（TimestampGenerator::getCurrentFrameCount）
         * @param frameIntervalSec 全局帧间隔（秒，即 1.0 / getFrameRate()）
         * @return 外推后的期望位置（秒）
         */
        double expectedSec(qint64 nowFrameCount, double frameIntervalSec) const;
    };

    /**
     * @brief 【协议 v3】沿事件载荷：write() 内沿时刻的精确快照（值语义）
     * 由 write() 锁内构造（状态更新与载荷严格同拍，无读间撕裂），锁外
     * 分发给所有订阅者。订阅契约见 SyncSharedState::addEdgeListener。
     */
    struct SyncEdgeEvent {
        enum class Kind { Started, Stopped };   ///< 源播放沿 / 源停止沿
        Kind    kind = Kind::Stopped;
        double  positionSec      = 0.0;  ///< 沿时刻源精确位置（起播点/定格点）
        qint64  anchorFrameCount = 0;    ///< 沿时刻全局帧计数（外推锚）
        quint64 version          = 0;    ///< 沿写入的心跳版本
        QString sourceId;                 ///< 沿来源标识
    };
    using SyncEdgeListener = std::function<void(const SyncEdgeEvent &)>;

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
         * playing 位翻转时（v3）同步构造沿事件并锁外分发给全部订阅者——
         * 分发在 writer 线程（帧钟）执行，见订阅线程契约。
         * @param positionSec 写入时刻的播放位置（秒）
         * @param anchorFrameCount 写入时刻对应的全局帧计数（TimestampGenerator::getCurrentFrameCount）
         * @param playing 是否处于播放态
         */
        void write(double positionSec, qint64 anchorFrameCount, bool playing);

        /**
         * @brief 【协议 v3】订阅播放沿事件（Started/Stopped）
         * 线程契约：回调在 writer 线程（源帧钟，MMCSS 高优先级）同步执行——
         * 回调内【只允许排队转发（QMetaObject::invokeMethod QueuedConnection
         * 投递到从机自己线程），禁止做重活、禁止重入 read()/write()（互斥
         * 非递归=死锁）】。接收端析构前必须 removeEdgeListener（先退订后
         * 析构；回调闭包应按值捕获 QPointer 守卫接收者，兜底悬垂）。
         * @param listener 回调（空回调自动忽略）
         * @return 订阅 id（removeEdgeListener 用；状态对象亡时失效）
         */
        quint64 addEdgeListener(SyncEdgeListener listener);

        /**
         * @brief 退订沿事件（析构/换源时必须调用）
         */
        void removeEdgeListener(quint64 id);

        /**
         * @brief 源失效/恢复（不递增 version，仅影响 active）
         */
        void setActive(bool active);

        /**
         * @brief 读取状态快照（互斥保护下的值拷贝）
         */
        SyncState read() const;

        /**
         * @brief 便捷方法：读取快照并用全局时钟外推到"此刻"的期望位置
         * 等价于 read().expectedSec(getCurrentFrameCount(), 1.0/getFrameRate())
         * @return 外推后的期望位置（秒）；源无效或暂停时为定格位置
         */
        double expectedNowSec() const;

    private:
        mutable QMutex mutex;
        SyncState state;

        mutable QMutex listenerMutex;                 ///< 订阅表独立锁（沿分发不与状态读竞争）
        std::map<quint64, SyncEdgeListener> edgeListeners;
        quint64 nextEdgeListenerId = 1;
    };

    /**
     * @brief 从机侧跟随守卫：把协议头的心跳失联检测与沿转译
     *        收敛为一件（走带从机与发生器共用；头内联避免新增 DLL 导出面）
     *
     * 走带从机（有本地时钟）用 feed() 取沿事件驱动转移：
     * @code
     *   const SyncState snap = m_syncSource->read();
     *   const auto ev = m_syncGuard.feed(snap, m_syncWatchClock.elapsed());
     *   switch (ev) {
     *   case SyncFollowGuard::Event::Lost:      // 失联：跟随中立即停机
     *   case SyncFollowGuard::Event::StopEdge:  // 显式停止沿：立即停机
     *   case SyncFollowGuard::Event::StartEdge: // 播放沿：重锚起播（恢复即同步）
     *   case SyncFollowGuard::Event::None:      // 稳态：接管象限自判
     *   }
     * @endcode
     * 位置消费/发生器（无沿语义）可只调 lost() 参与 active 判定：
     *   @c active = snap.active && snap.playing && !guard.lost(snap, nowMs)
     *
     * 语义要点（与文件头协议注释一一对应）：
     *   - 静默失联仅在源声称播放中判定（播放中源有持续心跳义务）；源暂停
     *     时允许静默（暂停无心跳义务），暂停中的失联只由 active=false 表达；
     *   - 判 Lost 后跟随基准复位，冻结快照（version 不变、playing 冻结为
     *     true）每拍持续判 Lost——不会把死源误判为播放沿；源重启（version
     *     前进）即恢复，恢复首拍按快照态转译（playing=true → StartEdge，
     *     「恢复即同步」）；
     *   - 首见活跃源建立基准：playing=true 产出 StartEdge（连接即同步），
     *     playing=false 产出 None（不产伪沿）；
     *   - **跟随态 vs 本地接管态**（从机自行维护 bool，沿权威翻转）：跟随态
     *     （StartEdge 起、StopEdge/Lost 止）下位置口径来自源；本地接管态
     *     （源暂停/失联期间用户手动走带）落回本地时钟——失联不打断本地
     *     播放，位置纠偏/跟随仅限跟随态（源播放沿=无条件重新接管）。
     */
    struct SyncFollowGuard {
        /// 心跳静默判定窗 = 失联检测声明值 - 采样窗（160ms；>源帧间隔×3，
        /// 防单帧写入抖动误判）。引用协议常量保证误差预算单一来源。
        static constexpr qint64 kSourceSilenceMs =
            kSyncFailDetectMs - kSyncSampleBudgetMs;

        enum class Event {
            None,       ///< 无沿（稳态）
            StartEdge,  ///< 源播放沿（false→true / 失联恢复首见播放）
            StopEdge,   ///< 源停止沿（true→false）
            Lost        ///< 失联（version 静默 / active=false）
        };

        quint64 lastVersion = 0;      ///< 最近看到的心跳版本
        qint64  lastVersionMs = 0;    ///< 最近心跳到达时刻（nowMs 单调毫秒基准）
        bool    tracking = false;     ///< 当前是否在跟随活跃源
        bool    lastPlaying = false;  ///< 沿检测基准（最近一次快照的播放态）

        /**
         * @brief 心跳/失联检测（feed 内部已调用；独立暴露供发生器复用）
         * version 变化先刷新静默基线；判失联时复位跟随基准。
         */
        bool lost(const SyncState &st, qint64 nowMs)
        {
            if (st.version != lastVersion) {
                lastVersion = st.version;
                lastVersionMs = nowMs;
            }
            if (!st.active
                    || (st.playing && nowMs - lastVersionMs > kSourceSilenceMs)) {
                tracking = false;
                lastPlaying = false;
                return true;
            }
            return false;
        }

        /**
         * @brief 快照转译为沿事件（失联优先）
         */
        Event feed(const SyncState &st, qint64 nowMs)
        {
            if (lost(st, nowMs)) {
                return Event::Lost;
            }
            if (!tracking) {
                // 首见活跃源（含失联恢复）：建立基准，不产伪停止沿
                tracking = true;
                lastPlaying = st.playing;
                return st.playing ? Event::StartEdge : Event::None;
            }
            if (st.playing != lastPlaying) {
                lastPlaying = st.playing;
                return st.playing ? Event::StartEdge : Event::StopEdge;
            }
            return Event::None;
        }

        /**
         * @brief 沿事件被消费方拒绝（如源位置超媒体时长待命）时回退沿基准，
         *        下一拍重发同沿——待命在源位置回拉后能自动恢复跟随
         */
        void rewindLastPlaying() { lastPlaying = !lastPlaying; }

        void reset()
        {
            lastVersion = 0;
            lastVersionMs = 0;
            tracking = false;
            lastPlaying = false;
        }
    };

    /**
     * @brief 节点端口数据类型：Sync（节点间同步载体）
     * 发布端（AudioDecoder/VideoDecoder 主机、时间线等）持续写入共享状态；
     * 跟随端（从机）通过端口连线取得同一共享句柄，在自己的循环里读取+外推。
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
