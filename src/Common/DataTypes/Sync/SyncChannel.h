//
// Created by WuBin on 2026/12/10.
// SyncData v2 协议层：SyncChannel——每条 SYNC 连线一个共享传输对象。
//
// ============================================================================
// 【SyncData v2 协议语义（2026-12-10 owner 拍板，唯一事实来源见
//   .workbuddy/syncdata-v2-design.md；本文件是第 2 节数据结构的实现）】
//
// 一句话模型：源节点持有唯一时间权威（Transport Authority），持续发布
// 「时钟指针」（状态快照，供外推）+ 离散「走带命令」（Play/Stop/Locate，
// 带权威位置）。v1 病根是「分发状态、让从机猜命令」；v2 立根是
// 「状态给位置、命令给语义」，两者都是一等公民。
//
// 三域模型：
//   D0 TransportSec  —— double positionSec，协议唯一正典域（有理数秒，
//                       不存量化值；SMPTE 帧号/视频帧/格点都是它的视图）；
//   D1 GlobalFrame   —— anchorFrameCount @ TimestampGenerator 50Hz，
//                       只做「现在→写时」外推换算，不做语义；
//   D2 LocalDomain   —— 从机私有（帧号/格点/切片/µs），换算收进
//                       SyncFollowerBase 的 DomainMap。
//
// 序与原子性：源端同一状态锁临界区内完成「更新快照 + 分配 envelope(seq)
// + 构造命令」，锁外先发状态信号、再发命令信号。同一连接内 Qt 排队信号
// 保序；命令里的权威位置在生效前覆盖快照外推值。
//
// 钟域边界：expectedSec 外推用本进程全局帧钟——仅限同进程节点图内传递。
//
// 本文件是并行第二实现（v2），不与 v1（SyncData.h/.cpp）互通、不修改之；
// 只继承 v1 被证明正确的原语：全局帧钟、误差预算常量单一来源、40ms 网格拍。
// ============================================================================
#pragma once

#include "../DataTypesExport.h"
#include <QObject>
#include <QMutex>
#include <QMetaObject>
#include <QMetaType>
#include <QString>
#include <chrono>
#include "SyncExpected.h"
#include <memory>

namespace NodeDataTypes {
namespace syncv2 {

/**
 * @brief 信封：快照与命令共用的传输头（term/seq 全序 + 诊断记账）
 */
struct DATATYPES_EXPORT SyncEnvelope {
    quint32 term         = 0;   ///< 源会话纪元：源重启/换媒体/手动重锚时 ++，从机全量重置
    quint64 seq          = 0;   ///< term 内单调序号（快照与命令共用同一计数器，全序）
    qint64  steadyNs     = 0;   ///< 源 steady_clock 纳秒（诊断/延迟核算，不参与外推）
    double  latencySec   = 0;   ///< 源申报输出管线延迟（音频缓冲/解码排空），从机统一补偿
    quint8  cascadeDepth = 0;   ///< 级联深度（误差预算记账：≤0.5 帧/跳）
    QString provenance;         ///< 溯源链 "srcA>srcB>"（诊断/环路检测）
};

/**
 * @brief 有理数帧率域（SMPTE TC 视图转换用）
 * fps = num/den 精确有理数（30000/1001 而非 29.97）；DF 仅对
 * 30000/1001、24000/1001 允许 true（SmpteCodec 负责校验）。
 */
struct DATATYPES_EXPORT TimeBase {
    qint32 num = 25, den = 1;   ///< fps = num/den 精确有理数
    bool   dropFrame = false;   ///< 仅 30000/1001、24000/1001 可 true
    double fps() const { return double(num) / double(den); }
};

/**
 * @brief 时钟指针：快照 =「源此刻应在哪」的连续陈述，从机外推用。
 * 值语义，线程安全读取的产物；不是走带指令。
 */
struct DATATYPES_EXPORT SyncState {
    SyncEnvelope env;
    double  positionSec      = 0;    ///< D0 正典连续秒（相对时间轴原点）
    qint64  anchorFrameCount = 0;    ///< D1 锚：写入时刻全局帧计数
    bool    playing          = false;
    bool    active           = true; ///< 失联位（源侧 setActive 可独立翻转，不递增 seq）
    TimeBase tc;                     ///< 源声明帧域（SMPTE 边界转换用，可选）

    /**
     * @brief 帧锚外推：写入时刻 → nowFrame 时刻源应处的位置
     * !active/!playing/帧间隔非法时不外推，返回定格位置。
     */
    double expectedSec(qint64 nowFrame, double frameIntervalSec) const {
        if (!active || !playing || frameIntervalSec <= 0.0) return positionSec;
        return positionSec + double(nowFrame - anchorFrameCount) * frameIntervalSec;
    }
};

/**
 * @brief 走带命令：语义事件，「源发生了什么」的离散陈述，携带权威位置。
 * 命令天然幂等（从机按 term/seq 去重）；命令里的权威位置在生效前覆盖
 * 快照外推值。
 */
struct DATATYPES_EXPORT SyncCommand {
    enum class Kind : quint8 { Play, Stop, Locate };
    SyncEnvelope env;
    Kind    kind        = Kind::Stop;
    double  positionSec = 0;   ///< Play=恢复点；Stop=权威定格位；Locate=新位
};

/**
 * @brief 跨线程共享的 v2 同步通道（源端唯一写者，N 个从机订阅）
 * 仿 v1 SyncSharedState 的共享句柄模式：端口连线传递 shared_ptr；
 * v2 区别在于命令是一等公民——源端 emitCommand 走独立信号推送语义事件，
 * 从机走带状态机只由命令驱动（快照仅供外推/轮询兜底）。
 *
 * 线程契约：
 *   - write()/emitCommand() 可在源任意线程调用；信号在锁外发射，
 *     从机以 QueuedConnection 接收（投递到从机自己线程）。
 *   - 自定义值类型跨线程 Queued 必需元类型注册：见 registerMetaTypes()。
 */
class DATATYPES_EXPORT SyncChannel : public QObject {
    Q_OBJECT
public:
    explicit SyncChannel(QString sourceId, QObject* parent = nullptr);

    /// 源端写快照：锁内定序（seq++），锁外发 stateWritten（先状态后命令）
    void write(SyncState next);
    /// 源端发走带命令：锁内 seq++，锁外发 commandEmitted
    void emitCommand(SyncCommand cmd);
    /// 失联位（不递增 seq，仅置 active；锁外补发一次 stateWritten 供订阅方感知）
    void setActive(bool active);

    /// 读取状态快照（互斥保护下的值拷贝）
    SyncState read() const;

    /// read + 帧锚外推到「此刻」，返回 D0 正典外推值。
    /// 注意：源 latencySec 补偿在从机基类 authoritativeNowSec() 内做
    /// （从机对齐「可听/可见位」= 外推值 − 源申报管线延迟），通道层不扣，
    /// 保证 D0 正典域纯净（命令载荷与快照同域直接可比）。
    double expectedNowSec() const;

    /// 源会话纪元推进（源重启/换媒体/手动重锚）：term++ 并重置序号起点
    void bumpTerm() { ++m_term; }

    static void registerMetaTypes();   ///< 元类型注册（构造函数内自动调用）

signals:
    void stateWritten(NodeDataTypes::syncv2::SyncState st);
    void commandEmitted(NodeDataTypes::syncv2::SyncCommand cmd);

private:
    mutable QMutex m_mutex;
    SyncState m_state;
    quint32 m_term = 0;   ///< 当前源会话纪元（write 侧在此基上分配 env.term）
    quint64 m_seq = 0;    ///< 单一计数器：快照与命令共享全序
};

using ChannelHandle = std::shared_ptr<SyncChannel>;

} // namespace syncv2
} // namespace NodeDataTypes

Q_DECLARE_METATYPE(NodeDataTypes::syncv2::SyncState)
Q_DECLARE_METATYPE(NodeDataTypes::syncv2::SyncCommand)
