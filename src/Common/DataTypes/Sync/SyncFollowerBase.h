//
// Created by WuBin on 2026/12/10.
// SyncData v2 从机基类：订阅/去重/失联守卫/伺服决策/committed 属主权
// 全部收在基类；节点只实现四命令的具体引擎动作与纠偏动作物理实现。
//
// ============================================================================
// 【职责边界（syncdata-v2-design.md §2）】
//   基类拥有：订阅/退订（Queued 投递到从机线程+析构自动断开）、term/seq
//   幂等去重、轮询兜底伪命令转译（PollBasis 封死在基类内部）、失联静默
//   守卫（复用 v1 常量 kSyncFailDetectMs/kSyncSampleBudgetMs，160ms 静默
//   +40ms 采样）、40ms 网格对齐 QTimer（单调钟实现，v2 修复 v1 的 R5——
//   不用 QDateTime 墙钟）、伺服律（R1 规格：±0.5 帧保持带/Slew/Step/
//   Seek 分级，决策在基类、动作下沉节点）、DomainMap 域换算、committed
//   属主权与回跳不变量、applyPlay 拒收重试状态机。
//
//   节点拥有：四命令的具体引擎动作（applyPlay/applyStop/applyLocate）、
//   纠偏动作物理实现（applyCorrection；owner 修订：音频不实现 Slew，
//   只用 Step）、D2 渲染、面板绑定 committedSec()。
//
// 【committed 三位一体】面板读数 = 恢复起播点 = 伺服比较基准（执行位，
// 非显示粉饰）。倒退仅三个合法入口：Stop/Locate/Play 重定位——轮询伺服
// 永不倒退；无命令记录的 committed 减小 = 协议违约（debug 断言+运行期丢弃）。
// 推进路径三入口：命令（Play/Stop/Locate）对齐权威位；Clockless 基类按
// authoritativeNowSec 外推推进；Clocked 节点经 reportEnginePosition 上报引擎积分位。
//
// 【latencySec 补偿口径】源 positionSec 以引擎写入位申报（超前可听/可见位
// latencySec）；authoritativeNowSec() 在外推值上扣减 env.latencySec，使
// 从机的伺服基准/渲染目标对齐「可听/可见位」。命令载荷与快照同域（同一
// 引擎写入位口径），committed 不二次补偿——伺服两端同域直接可比。
// ============================================================================
#pragma once

#include "SyncChannel.h"
#include <QObject>
#include <QTimer>
#include <QElapsedTimer>
#include "SyncExpected.h"

namespace NodeDataTypes {
namespace syncv2 {

/// applyPlay 拒收原因（R3：EOF 待命沿拒收 → 基类持重试状态机）
enum class Refusal : quint8 {
    EofStandby,   ///< 引擎已到媒体末尾待命：等源回拉新 Locate（同 seq 语义重发）
    EngineBusy,   ///< 引擎忙（解码管线占用/走带控制器切换中）：下拍重试
    Unsupported,  ///< 节点不支持该命令语义（视为已消费，不重试）
};

/// D0→D2 域换算表（从机私有域参数，禁止散落节点做换算）
struct DATATYPES_EXPORT DomainMap {
    double framesPerSec = 25.0;   ///< D0→本地帧：frame = sec * framesPerSec
    double periodSec    = 0.0;    ///< D0→格点：frac = sec / period（0=无格点）
    double latencySec   = 0.0;    ///< 从机自身输出延迟（节点私有申报，基类仅记账）
};

/**
 * @brief v2 从机基类：有钟（Clocked/Servo）与无钟（Clockless）共用
 *
 * 用法：节点继承本类，实现四个纯虚动作 + domain()；
 * 连线建立时 attach(channel)，断开/析构时自动退订；
 * 面板读数只绑定 committedSec()（三位一体权威位）。
 */
class DATATYPES_EXPORT SyncFollowerBase : public QObject {
    Q_OBJECT
public:
    enum class Mode { Clockless, Clocked };

    explicit SyncFollowerBase(Mode m, QObject* parent = nullptr);
    ~SyncFollowerBase() override;

    void attach(ChannelHandle ch);   ///< 订阅（Queued 投递到本线程）+ term 重置
    void detach();                   ///< 退订（析构自动调用）

    /// ★ 面板唯一读数来源（执行位=显示位=恢复起播点，三位一体）
    double committedSec() const { return m_committedSec; }
    bool   isFollowing() const { return m_following; }

    /// 本地接管：脱离跟随（committed 属主权转本地，reportEnginePosition 任意
    /// 方向合法；订阅保留，命令消费暂停但 (term,seq) 水位照常推进——恢复后
    /// 旧命令不重放）。拦截白名单：Play 放行并自动 resume（本地播放中源恢复
    /// =重新跟随，v1 恢复沿语义忠实映射）；Stop/Locate 只推水位不 dispatch
    /// （接管中源停不打断本地播放）。失联守卫与伺服在接管期间暂停。
    void suspendFollowing();
    /// 回归跟随（下拍轮询伪命令转译首见再同步；源播放中→Play 伪命令跳源位）
    void resumeFollowing();

    enum class Correct : quint8 { None, Slew, Step, Seek };
    /// 纠偏动作物理实现（决策在基类伺服律）：Slew 连续微速逼近 /
    /// Step 丢补帧/切片边界 / Seek 大差硬拉（基类已限频 ≥200ms）。
    /// 纠偏后引擎位置经 reportEnginePosition 回报基类。
    virtual void applyCorrection(double errSec, Correct how) = 0;

    virtual DomainMap domain() const = 0;

    /// 无钟从机便捷：此刻权威位（外推值，已补偿源申报 latencySec）。
    /// 有钟从机伺服基准同源：err = authoritativeNowSec() − committedSec()。
    double authoritativeNowSec() const;

    void startWatch();   ///< 启动基类 40ms 网格拍（单调钟网格对齐）
    void stopWatch();    ///< 停止网格拍（detach 自动调用）

    /// Clocked 从机引擎积分位上报：节点自主推进/纠偏/用户接管后，回报引擎
    /// 实际位置，基类经 setCommitted 写入（面板读数与伺服基准同源推进）。
    /// public：组合式从机宿主（非 SyncFollowerBase 子类，如主时间轴
    /// TimelineSyncFollower）经引擎 tick 信号驱动上报（v2 Clocked 挂点）。
    /// 跟随中倒退被守卫拒绝（协议：伺服期收敛靠源位逼近，不回拉；
    /// 节点超前时用降速/冻结逼近，禁止回拉）；接管态（!following）允许任意方向。
    void reportEnginePosition(double sec);

protected:
    /// Play：committed==positionSec 直接起播（零 seek）；否则先定位再起播（忠实，非回跳）。
    /// 返回拒收（EOF 待命/引擎忙）时基类按同 seq 语义重试。
    virtual expected<void, Refusal> applyPlay(const SyncCommand& cmd) = 0;
    /// Stop：引擎停推 + 定格（setCommitted 由基类按命令权威位对齐，零可见跳变）
    virtual void applyStop(const SyncCommand& cmd) = 0;
    /// Locate：忠实跳到新位（唯一合法的「无 Play 的位置突变」来源）
    virtual void applyLocate(const SyncCommand& cmd) = 0;

private slots:
    void onCommand(NodeDataTypes::syncv2::SyncCommand cmd);  ///< 命令主路（Qt Queued）
    void onStateWritten(NodeDataTypes::syncv2::SyncState st);///< 心跳基线刷新（可选快路）
    void onWatchTick();                                      ///< 轮询兜底 + 伺服拍

private:
    static double lockTolFrames() { return 0.5; }   ///< 锁定保持带（帧）
    static double stepMaxFrames() { return 1.0; }   ///< Slew/Step 分界（帧）

    /// committed 属主权唯一写入口；backwardAuthorized=false 时倒退=违约
    /// （debug 断言 + 运行期丢弃），倒退合法入口：Stop/Locate/Play 重定位。
    void setCommitted(double sec, bool backwardAuthorized);

    /// 命令消费主路（命令主路与轮询伪命令转译共用，保证幂等动作同源）
    void dispatchCommand(const SyncCommand& cmd);
    /// 失联定格：跟随中静默 → 原地停机（committed=本地当前位，物理静默例外）
    void onSourceLost(const SyncState& snap);
    /// 轮询兜底伪命令转译（快照变化 → 与命令同语义的伪命令）
    void pollTranslate(const SyncState& snap);

    /// Seek 限频（≥200ms）
    static constexpr qint64 kSeekMinIntervalMs = 200;

    /// 轮询转译基准（v1 rewindLastPlaying 的替代——状态封死在基类内部，
    /// 消费端不可触碰；拒收不推进 basis，下拍自动重发）
    struct PollBasis {
        quint32 term = 0;           ///< 最近消费快照的源会话纪元
        quint64 seq  = 0;           ///< 最近消费快照序号（命令共享全序，去重基准）
        bool    lastPlaying  = false; ///< 沿检测基准（最近快照播放态）
        double  lastPositionSec = 0;  ///< !playing 期间 Locate 检测基准（S1）
        bool    hadSource = false;    ///< 首见活跃源基准（不产伪停止沿）
    };

    double m_committedSec = 0;      ///< committed 三位一体权威位
    bool   m_following   = false;   ///< 跟随态（源命令起、Stop/Lost 止）
    bool   m_suspended   = false;   ///< 本地接管态（suspendFollowing 置位：命令消费暂停、伺服暂停）
    Mode   m_mode;
    ChannelHandle m_channel;
    QMetaObject::Connection m_cmdConn, m_stateConn;

    PollBasis m_basis;              ///< 轮询转译基准（封死在基类）
    quint32 m_termSeen = 0;         ///< 当前源会话纪元（term 变更=隐式 Locate 全量重置）
    quint64 m_lastSeq = 0;          ///< 最近消费 (term,seq) 水位（幂等去重，快照命令共用）
    quint64 m_lastObservedSeq = 0;  ///< 最近观察到的快照/命令 seq（失联静默心跳基准）
    qint64  m_lastSeqMs = 0;        ///< 最近 seq 前进时刻（单调毫秒，失联静默基准）
    bool    m_hadCommand = false;   ///< 是否已建立 seq 水位（首包不判丢）

    SyncCommand m_retryCmd{};       ///< applyPlay 拒收重试（同 seq 语义重发）
    bool m_retryActive = false;

    QTimer        m_watchTimer;     ///< 40ms 网格拍（singleShot 逐拍重排实现网格对齐）
    /// 【弃用 2026-12-11，保留占位防 ABI 变更】单调钟网格基准——已全部换用
    /// NodeDataTypes::monoNowMs()（steady_clock 当前坐标）。历史教训：
    /// msecsSinceReference() 是 start() 时刻的冻结坐标，当"当前时刻"用会
    /// 使一切差值判定（限频/静默窗）差值恒 0——Seek 限频首次后锁死、
    /// 失联守卫永不触发（主 Timeline 播放中跳转不跟随的根因）。
    QElapsedTimer m_gridClock;
    qint64        m_lastSeekMs = 0; ///< Seek 限频基准
};

} // namespace syncv2
} // namespace NodeDataTypes
