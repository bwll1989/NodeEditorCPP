//
// Created by WuBin on 2026/12/10.
// SyncFollowerBase 实现：命令主路 + 轮询兜底伪命令转译 + 失联守卫 + 伺服律。
//
#include "SyncFollowerBase.h"

#include "../SyncData.h"          // 复用 v1 协议常量（kSyncFailDetectMs 等，只读引用）
#include "TimestampGenerator/TimestampGenerator.hpp"

#include <QMutexLocker>
#include <algorithm>
#include <cassert>

namespace NodeDataTypes {
namespace syncv2 {

namespace {
/// 失联静默判定窗（ms）= 失联检测声明值 − 采样窗 = 160ms。
/// 引用 v1 协议常量保证误差预算单一来源（防一数两处）。
constexpr qint64 kSourceSilenceMs = kSyncFailDetectMs - kSyncSampleBudgetMs;
} // namespace

SyncFollowerBase::SyncFollowerBase(Mode m, QObject* parent)
    : QObject(parent)
    , m_mode(m)
{
    SyncChannel::registerMetaTypes();
    // 网格拍用 singleShot 逐拍重排：每拍按单调钟网格重算下一次间隔，
    // 多从机 tick 收敛到同一批单调网格点（互差 <5ms，v2 修复 R5：
    // 以 QElapsedTimer::msecsSinceReference 取代 v1 的 QDateTime 墙钟）。
    m_gridClock.start();
    m_watchTimer.setTimerType(Qt::PreciseTimer);
    m_watchTimer.setSingleShot(true);
    connect(&m_watchTimer, &QTimer::timeout, this, &SyncFollowerBase::onWatchTick);
}

SyncFollowerBase::~SyncFollowerBase()
{
    detach();
}

void SyncFollowerBase::attach(ChannelHandle ch)
{
    detach();
    if (!ch) return;

    m_channel = std::move(ch);

    // 全量重置基准：新通道 = 新源会话（term 从头认识）
    m_termSeen = 0;
    m_basis    = {};
    m_lastSeq  = 0;
    m_hadCommand    = false;
    m_following     = false;
    m_suspended     = false;
    m_retryActive   = false;
    m_lastObservedSeq = 0;

    // 命令主路：QueuedConnection 投递到从机自己线程（跨线程必需元类型注册，
    // SyncChannel::registerMetaTypes 已保证）；同连接内 Qt 排队信号保序
    //（先 stateWritten 后 commandEmitted）。
    m_cmdConn = connect(m_channel.get(), &SyncChannel::commandEmitted,
                        this, &SyncFollowerBase::onCommand, Qt::QueuedConnection);
    m_stateConn = connect(m_channel.get(), &SyncChannel::stateWritten,
                          this, &SyncFollowerBase::onStateWritten, Qt::QueuedConnection);
    startWatch();
}

void SyncFollowerBase::detach()
{
    if (m_cmdConn)   { disconnect(m_cmdConn);   m_cmdConn   = QMetaObject::Connection(); }
    if (m_stateConn) { disconnect(m_stateConn); m_stateConn = QMetaObject::Connection(); }
    stopWatch();
    m_channel.reset();
    m_following   = false;
    m_suspended   = false;
    m_retryActive = false;
}

void SyncFollowerBase::suspendFollowing()
{
    m_suspended   = true;
    m_following   = false;   // committed 属主权转本地：reportEnginePosition 任意方向合法
    m_retryActive = false;   // 挂起的 Play 重试作废：恢复后需源重新下发
}

void SyncFollowerBase::resumeFollowing()
{
    if (!m_suspended) return;
    m_suspended   = false;
    m_following   = false;
    m_retryActive = false;
    // 强制下拍 pollTranslate 走「首见活跃源」再同步分支：源播放中→伪 Play
    // 跳源位；源暂停中→仅重建基准等沿。水位（m_lastSeq/m_lastObservedSeq）
    // 与 m_basis 保持：接管期间命令照常推进，旧命令不重放。
    m_basis.hadSource = false;
}

void SyncFollowerBase::startWatch()
{
    if (!m_gridClock.isValid()) m_gridClock.start();
    // 对齐 40ms 网格：距网格过近顺延一个周期防忙等（复用 v1 网格算法）
    m_watchTimer.start(static_cast<int>(
        syncGridNextDelayMs(kSyncSampleBudgetMs, m_gridClock.msecsSinceReference())));
}

void SyncFollowerBase::stopWatch()
{
    m_watchTimer.stop();
}

double SyncFollowerBase::authoritativeNowSec() const
{
    if (!m_channel) return m_committedSec;
    // 单次读取 + 本地外推（与 SyncChannel::expectedNowSec 同式，避免双读撕裂）
    const SyncState snap = m_channel->read();
    auto* gen = TimestampGenerator::getInstance();
    const qint64 nowFrame = gen ? gen->getCurrentFrameCount() : snap.anchorFrameCount;
    const double intervalSec = gen ? (1.0 / gen->getFrameRate()) : 0.0;
    double now = snap.expectedSec(nowFrame, intervalSec);
    // latencySec 补偿：源 positionSec 以引擎写入位申报（超前可听/可见位
    // latencySec），从机显示/执行对齐「可听/可见位」故扣除。仅播放中外推
    // 时补偿；定格位由 Stop 命令权威携带（协议权威口径，不二次补偿）。
    if (snap.active && snap.playing) now -= snap.env.latencySec;
    return now;
}

void SyncFollowerBase::onStateWritten(SyncState st)
{
    // 心跳快路：seq 前进即刷新静默基线（比 40ms 轮询更早感知活跃）
    const qint64 nowMs = m_gridClock.isValid() ? m_gridClock.msecsSinceReference() : 0;
    if (st.env.seq > m_lastObservedSeq) {
        m_lastObservedSeq = st.env.seq;
        m_lastSeqMs = nowMs;
    }
}

void SyncFollowerBase::onCommand(SyncCommand cmd)
{
    dispatchCommand(cmd);
}

void SyncFollowerBase::dispatchCommand(const SyncCommand& cmd)
{
    if (!m_channel) return;   // 排队信号可能在 detach 后到达：丢弃

    // S3：term 变更（源重启/换媒体）= 隐式 Locate，从机全量重置
    if (cmd.env.term != m_termSeen) {
        m_termSeen   = cmd.env.term;
        m_basis      = {};
        m_basis.term = cmd.env.term;
        m_lastSeq    = 0;
        m_lastObservedSeq = 0;
        m_hadCommand = false;
        m_following  = false;
        m_retryActive = false;
    }

    // (term,seq) 幂等去重：命令天然幂等，重复/过期直接丢弃
    if (m_hadCommand && cmd.env.seq <= m_lastSeq) return;

    // 新命令作废旧的 Play 拒收重试（源已给出更新的语义事件）
    if (m_retryActive && cmd.env.seq > m_retryCmd.env.seq) m_retryActive = false;

    m_lastSeq  = cmd.env.seq;
    m_hadCommand = true;
    if (m_gridClock.isValid()) m_lastSeqMs = m_gridClock.msecsSinceReference();

    // 接管态拦截（水位已推进，恢复后旧命令不重放）：白名单——Play 放行并
    // 自动结束接管（本地播放中源恢复播放=重新跟随，v1 恢复沿语义忠实映射）；
    // Stop/Locate 只推水位不 dispatch（12-08：接管中源停不打断本地播放）。
    if (m_suspended) {
        if (cmd.kind != SyncCommand::Kind::Play) return;
        m_suspended = false;
    }

    switch (cmd.kind) {
    case SyncCommand::Kind::Play: {
        // 恢复时序：从机 committed==恢复位（常态）→ 直接起播零跳变；
        // 不等（EOF 待命/晚挂载/Locate 后）→ 节点内定位后起播（忠实，非回跳）。
        m_following = true;
        auto result = applyPlay(cmd);
        if (result.has_value()) {
            m_retryActive = false;
            // committed 对齐恢复点（Play 重定位是回跳守卫的合法入口）
            setCommitted(cmd.positionSec, /*backwardAuthorized=*/true);
        } else if (result.error() == Refusal::Unsupported) {
            // 语义不支持：视为已消费，不重试
            m_following = false;
            setCommitted(cmd.positionSec, /*backwardAuthorized=*/true);
        } else {
            // EOF 待命/引擎忙：基类持重试状态机（同 seq 语义重发），
            // 直到成功、源回拉新 Locate 或新命令到达；无 rewindLastPlaying。
            m_retryCmd    = cmd;
            m_retryActive = true;
            m_following   = false;
        }
        break;
    }
    case SyncCommand::Kind::Stop:
        // 定格一致性：引擎停推 + committed 对齐权威定格位（冻结态对齐，
        // 零可见跳变）；Stop 是回跳守卫的合法入口（倒退 ≤半帧）
        m_following  = false;
        m_retryActive = false;
        applyStop(cmd);
        setCommitted(cmd.positionSec, /*backwardAuthorized=*/true);
        break;
    case SyncCommand::Kind::Locate:
        // Locate：忠实跳到新位；不改变跟随态（源可在播放中或暂停中重锚）
        m_retryActive = false;
        applyLocate(cmd);
        setCommitted(cmd.positionSec, /*backwardAuthorized=*/true);
        break;
    }
}

void SyncFollowerBase::onSourceLost(const SyncState& snap)
{
    // 失联定格（物理静默，唯一例外）：committed=本地当前位，偏差 ≤200ms
    // 协议如实声明。跟随中立即停机；本地接管态不受影响（following 已 false）。
    if (m_following) {
        m_following  = false;
        m_retryActive = false;
        SyncCommand frozen;
        frozen.kind        = SyncCommand::Kind::Stop;
        frozen.env         = snap.env;
        frozen.positionSec = m_committedSec;   // 本地当前位（不回跳、不 seek）
        applyStop(frozen);
    }
    // 复位跟随基准：源重启（seq 前进）即恢复，恢复首拍按快照态转译
    m_basis.hadSource = false;
}

void SyncFollowerBase::pollTranslate(const SyncState& snap)
{
    // 每个快照只消费一次（快照与命令共用同一 seq 计数器，水位判定天然幂等）
    if (m_basis.hadSource && snap.env.seq <= m_basis.seq) return;

    const bool termChanged = m_basis.hadSource && snap.env.term != m_basis.term;
    if (!m_basis.hadSource || termChanged) {
        // 首见活跃源 / term 变更（S3 隐式 Locate 的轮询兜底路径——命令主路
        // 通常先到，这里兜底全量重置，不产伪停止沿）
        const bool wasFollowing = m_following;
        m_basis.term = snap.env.term;
        m_basis.lastPlaying = snap.playing;
        m_basis.lastPositionSec = snap.positionSec;
        m_basis.seq = snap.env.seq;
        m_basis.hadSource = true;
        m_following  = false;
        m_retryActive = false;
        if (termChanged && wasFollowing) {
            SyncCommand locate;
            locate.kind        = SyncCommand::Kind::Locate;
            locate.env         = snap.env;
            locate.positionSec = snap.positionSec;
            applyLocate(locate);
            setCommitted(snap.positionSec, /*backwardAuthorized=*/true);
            return;
        }
        if (!termChanged && snap.active && snap.playing) {
            // 首见活跃播放源：转译伪 Play（连接即同步，恢复即同步）
            SyncCommand play;
            play.kind        = SyncCommand::Kind::Play;
            play.env         = snap.env;
            play.positionSec = snap.positionSec;
            dispatchCommand(play);
        }
        return;
    }

    m_basis.seq = snap.env.seq;

    if (snap.playing != m_basis.lastPlaying) {
        // 播放态沿转译（轮询兜底；命令主路先到时此处同沿自动幂等去重）
        m_basis.lastPlaying = snap.playing;
        SyncCommand c;
        c.kind = snap.playing ? SyncCommand::Kind::Play : SyncCommand::Kind::Stop;
        c.env  = snap.env;
        c.positionSec = snap.positionSec;
        dispatchCommand(c);
        return;
    }

    // S1 不变量兜底：!playing 期间快照 positionSec 恒定除非 Locate——
    // 定格期间位置变化 = 源侧 Locate（拖动/归零/重锚）的伪命令转译
    if (!snap.playing && snap.positionSec != m_basis.lastPositionSec) {
        m_basis.lastPositionSec = snap.positionSec;
        SyncCommand locate;
        locate.kind        = SyncCommand::Kind::Locate;
        locate.env         = snap.env;
        locate.positionSec = snap.positionSec;
        dispatchCommand(locate);
    }
}

void SyncFollowerBase::onWatchTick()
{
    // 网格对齐：按单调钟重排下一拍（singleShot 逐拍重排，多从机同拍发现）
    const qint64 nowMs = m_gridClock.isValid() ? m_gridClock.msecsSinceReference() : 0;
    m_watchTimer.start(static_cast<int>(
        syncGridNextDelayMs(kSyncSampleBudgetMs, nowMs)));

    if (!m_channel) return;
    const SyncState snap = m_channel->read();

    // ---- 本地接管态（suspended）：观察水位照常推进，失联守卫与伺服跳过 ----
    // 伪命令转译仍运转：Play 伪命令经 dispatchCommand 白名单放行=自动重新
    // 跟随（v1 恢复沿语义）；Stop/Locate 伪命令被拦截，只推水位。
    if (m_suspended) {
        if (snap.env.seq != m_lastObservedSeq) {
            m_lastObservedSeq = snap.env.seq;
            m_lastSeqMs = nowMs;
        }
        pollTranslate(snap);
        return;
    }

    // ---- 失联静默守卫（复用 v1 常量：160ms 静默 + 40ms 采样 ≤200ms 判定）----
    // 静默仅在源声称播放中判定（播放中源有持续心跳义务）；源暂停时允许静默。
    if (snap.env.seq != m_lastObservedSeq) {
        m_lastObservedSeq = snap.env.seq;
        m_lastSeqMs = nowMs;
    }
    const bool lost = !snap.active
        || (snap.playing && m_lastObservedSeq > 0
            && nowMs - m_lastSeqMs > kSourceSilenceMs);
    if (lost) {
        onSourceLost(snap);
        return;
    }

    // ---- 轮询兜底：快照差异转译伪命令（命令主路丢失时的恢复通道）----
    pollTranslate(snap);

    // ---- applyPlay 拒收重试状态机（同 seq 语义重发，等源回拉新 Locate）----
    if (m_retryActive) {
        auto result = applyPlay(m_retryCmd);
        if (result.has_value()) {
            m_retryActive = false;
            m_following   = true;
            setCommitted(m_retryCmd.positionSec, /*backwardAuthorized=*/true);
        }
        // 仍拒收：保持待命，下拍重试（EOF 待命等源回拉）
    }

    // ---- Clockless 模式：基类外推推进 committed（节点无引擎，面板读数=权威位）----
    // 仅前进：播放中外推值单调；起始 latencySec 窗口内持位不回写（防守卫断言）。
    if (m_mode == Mode::Clockless) {
        if (m_following && snap.playing) {
            const double nowAdv = authoritativeNowSec();
            if (nowAdv > m_committedSec)
                setCommitted(nowAdv, /*backwardAuthorized=*/false);
        }
        return;
    }

    // ---- R1 伺服律（Clocked 模式）----
    if (!m_following || !snap.playing) return;   // 接管象限：用户意志优先

    const double now   = authoritativeNowSec();
    const double err   = now - m_committedSec;
    const double fps   = domain().framesPerSec;
    const double frame = fps > 0.0 ? (1.0 / fps) : (1.0 / 25.0);
    if (std::abs(err) <= lockTolFrames() * frame) return;              // 锁定保持带
    if (std::abs(err) <= stepMaxFrames() * frame) {
        applyCorrection(err, Correct::Slew);                            // ≤1 帧：微速逼近
    } else if (std::abs(err) <= 2.0 * frame) {
        applyCorrection(err, Correct::Step);                            // ≤2 帧：丢补一级
    } else {
        if (nowMs - m_lastSeekMs >= kSeekMinIntervalMs) {               // Seek 限频 ≥200ms
            m_lastSeekMs = nowMs;
            applyCorrection(err, Correct::Seek);
        }
    }
}

void SyncFollowerBase::reportEnginePosition(double sec)
{
    // 引擎积分位上报 → setCommitted 唯一通道：面板读数与伺服基准同源推进。
    // 跟随中倒退被守卫拒绝（伺服期收敛靠源位逼近，不回拉）；
    // 接管态（!following，用户手动走带/失联本地接管）允许任意方向更新。
    setCommitted(sec, /*backwardAuthorized=*/!m_following);
}

void SyncFollowerBase::setCommitted(double sec, bool backwardAuthorized)
{
    const double fps   = domain().framesPerSec;
    const double eps   = fps > 0.0 ? (0.5 / fps) : 0.02;   // 半帧浮点容差
    if (!backwardAuthorized && sec < m_committedSec - eps) {
        // 回跳操作性定义：committed 减小事件若无对应 (term,seq) 命令记录
        // = 协议违约（debug 断言 + 运行期丢弃）。轮询伺服拍永不倒退——
        // 本函数仅在 Stop/Locate/Play 命令入口被授权调用。
        Q_ASSERT_X(false, "SyncFollowerBase::setCommitted",
                   "committed 回跳且无命令授权（协议违约）");
        return;
    }
    m_committedSec = sec;
}

} // namespace syncv2
} // namespace NodeDataTypes
