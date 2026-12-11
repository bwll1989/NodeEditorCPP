#include "TimelinePlaybackController.hpp"

#include <cstdint>

#include "MsRuntimeBridge.hpp"                            // ms::MsRuntimeBridge（同目录）
#include "QtTimelineModelAdapter.hpp"                     // ms::QtTimelineModelAdapter
#include "SendScheduler.hpp"                              // ms::PlaybackSendScheduler（发送调度线程）
#include "TimelineAudioBusHost.hpp"                       // ms::TimelineAudioBusHost
#include "TimelineSyncFollower.hpp"                      // ms::TimelineSyncFollower（外部时钟跟随器）
#include "../PreviewCanvasWidget/PreviewRenderer.hpp"     // ms::PreviewRenderer
#include "../../Common/TimeLineBase/BaseTimeLineWidget.h" // BaseTimelineWidget + DefaultTimeLineToolBar
#include "../../Common/Devices/StatusContainer/StatusContainer.h" // 状态镜像单例
#include "../../Common/Devices/StatusContainer/GlobalEventBus.hpp" // GlobalEvent/GlobalEventBus（全局命名空间）
#include "../../Common/BaseClass/TimeLineDefines.h"       // QtTimeline::usToFrames/framesToUs（PAL 25fps）

namespace ms {

// ============================================================================
// OSC 地址树：前缀与旧 TimeLineWidget 面板级 alias "timeline/master" 一致
//（旧面板已退役，地址空间复用，外部控制脚本零迁移）。
// ============================================================================
QString TimelinePlaybackController::address(const QString& rel) {
    const QString norm = rel.startsWith('/') ? rel : ('/' + rel);
    return QStringLiteral("/timeline/master") + norm;
}

TimelinePlaybackController::TimelinePlaybackController(const Deps& deps, QObject* parent)
    : QObject(parent),
      runtime_(deps.runtime),
      preview_(deps.preview),
      audioBus_(deps.audioBus),
      adapter_(deps.adapter),
      timeline_(deps.timeline)
{
    // ---- 40ms tick 定时器（=PAL 帧长=伺服网格拍长）：仅播放期运行（play 启动 / pause·stop 停止，
    // 非播放期零开销）；tick 推进播放头后：回显时间轴（setPlayheadFromRuntimeUs
    // 静态调基类，绕开 onSetPlayheadPos 虚派发不发 seek——防回环）。画布
    // 不出场（pull 泵自动跟进）。
    tick_ = new QTimer(this);
    tick_->setTimerType(Qt::PreciseTimer);
    connect(tick_, &QTimer::timeout, this, [this] {
        // 播放权威时钟：桥会话播放中 → 以对齐时钟为唯一权威（预览 seekTo
        // 跟随，下发画面与本地预览同拍）；否则退回本地 PreviewRenderer
        // 状态机自驱 tick（未配显示端时的主路径）。
        std::int64_t us = -1;
        if (runtime_ && runtime_->running() && runtime_->playing()) {
            us = runtime_->sessionTimeUs();
            if (us < 0) return;
            if (preview_) preview_->seekTo(us); // 预览跟随会话播放头
        } else {
            if (!preview_ || !preview_->playing()) return;
            if (!preview_->tick()) return; // 非播放态/播放头未推进
            us = preview_->playheadUs();
        }
        // ---- 到头停止 / 循环（2026-11-16，对齐节点时间轴时钟语义）----
        // 播放头越过时间轴总长（TimelineLengthRole = m_lengthFrame = 最后
        // 片段末端，μs）时：loop 关 → 全链停止（handleStop：会话停+预览归
        // 零+tick 停+播放头回零，其内部 tick_->stop() 防重入）；loop 开 →
        // 全链回零续播（会话 seek + 音频 bus 重锚 + 预览回零，本拍按 0 回
        // 显，下一 tick 从头推进）。总长 ≤0（空时间轴）不设限保持旧行为。
        if (adapter_) {
            const qint64 totalUs = adapter_->data(
                QModelIndex(), TimelineRoles::TimelineLengthRole).toLongLong();
            if (totalUs > 0 && us > totalUs) {
                if (!looping_) {
                    handleStop();
                    return;
                }
                if (runtime_ && runtime_->running())
                    runtime_->cmdSeekToUs(0); // 会话播放头回零（display 跟随）
                if (audioBus_) audioBus_->commandSeek(0); // 音频重锚
                if (preview_) preview_->seekTo(0);        // 预览回零续播
                us = 0; // 本拍按回零后位置回显
            }
        }
        // 【2026-11-18 修】补守卫——同函数前后均判空 adapter_，此处裸解
        // 引用是唯一缺口（Deps.adapter 允许为空时每拍必崩）
        if (adapter_) {
            adapter_->setPlayheadFromRuntimeUs(us);
            // 播放头帧号反馈（PAL 25fps 四舍五入；经 StatusContainer 镜像后
            // statusUpdated 出站到 OSC/MQTT/WS 反馈端口）
            GlobalEventBus::instance()->publishState(
                address(QStringLiteral("/currentFrame")),
                static_cast<int>(QtTimeline::usToFrames(us)));
        }
        // 【v2 Clocked】播放头回显信号：TimelineSyncFollower 连接为
        // reportEnginePosition 挂点（仅播放中到达此处，us≥0）
        Q_EMIT playheadTickUs(us);
    });
    // ---- 工具栏播放三动作 → 统一 handle 方法（与外部 OSC 命令同源）----
    if (timeline_ && timeline_->toolbar) {
        connect(timeline_->toolbar, &DefaultTimeLineToolBar::playClicked, this,
                [this] { handlePlay(); });
        connect(timeline_->toolbar, &DefaultTimeLineToolBar::pauseClicked, this,
                [this] { handlePause(); });
        connect(timeline_->toolbar, &DefaultTimeLineToolBar::stopClicked, this,
                [this] { handleStop(); });
        // 【循环 2026-11-16】工具栏 loop 开关（点击翻转）→ 状态 + 反馈
        connect(timeline_->toolbar, &DefaultTimeLineToolBar::loopToggled, this,
                [this](bool on) { handleLoop(on); });
        // 【Gate 2026-12-07】wait=暂停：无独立 GO 键——播放键/空格经
        // handlePlay 首行清武装即续行（与常规播放共用同一套语义）。
    }
    // ---- seek 全链联动 ------------------------------------------------------
    // 视图拖播放头（适配器 80ms 节流后）/ OSC /currentFrame 命令跳转 →
    // 播放头位置变化三路同步：会话内跳转广播（Idle 时仅记录定位点）+
    // 音频 bus 重锚 + 预览 seekTo；画布内部 pull 泵检测播放头变化自动
    // 提交快照/重绘，此处无须手动刷新画布。
    if (adapter_) {
        connect(adapter_, &QtTimelineModelAdapter::seekRequestedUs, this,
                [this](std::int64_t us) { handleSeekTo(us); });
    }
    // ---- Gate 门控防呆超时（2026-12-07）-------------------------------------
    // 单发定时器：到点 = 自动放行（操作员漏操作的防呆——演出不至
    // 冻死在台上；timeoutUs=0 的 Gate 不启动）。播放/停止/seek 均取消。
    gate_timeout_ = new QTimer(this);
    gate_timeout_->setSingleShot(true);
    connect(gate_timeout_, &QTimer::timeout, this, [this] {
        std::fprintf(stderr, "gate: fool-proof timeout elapsed, releasing automatically\n");
        std::fflush(stderr);
        handlePlay(); // 武装态由 handlePlay 首行清武装后续行
    });
    // OSC 地址树绑定：/timeline/master/{play,pause,stop,
    // currentFrame} 订阅命令 + 播放控件注册 + 初始状态推送（详见 bindOsc）。
    bindOsc();
    // ---- 时敏指令发送调度线程（2026-11-22 治本）-----------------------------
    // Mapping/Artnet 逐帧发送独立线程，直读主时钟（不再受 GUI tick 抖动
    // 影响）。时钟源双域（与 tick lambda 同构）：会话播放优先 sessionTimeUs
    //（对齐时钟纯计算），否则预览状态机 playheadUs（2026-11-22 纯函数化
    // 后线程安全）；都不在播返回 -1 = 调度线程空闲休眠（播放状态机仍在
    // 本控制器——调度线程无 play/pause/stop 命令协议，时钟有无读数即播放
    // 态）。快照由适配器构建注入（setSendScheduler + rebuildSendSnapshot）。
    if (adapter_) {
        scheduler_ = std::make_unique<PlaybackSendScheduler>(
            [this]() -> std::int64_t {
                if (runtime_ && runtime_->running() && runtime_->playing())
                    return runtime_->sessionTimeUs();
                if (preview_ && preview_->playing())
                    return preview_->playheadUs();
                return -1;
            });
        adapter_->setSendScheduler(scheduler_.get());
        adapter_->rebuildSendSnapshot(); // 初始（空/装载后）快照
    }
    // ---- 外部时钟跟随器（2026-12-08 Sync 跟随链）---------------------------
    // 40ms 网格轮询 Registry 外部时钟源（LTC/MTC Decoder 经节点 SYNC 入口上交
    // 的 SyncSharedState）→ Chase 转译驱动本控制器（播放沿 play/pause、
    // 偏差超阈 seek 纠正）。无源=空转休眠零动作，常驻无副作用。
    sync_follower_ = std::make_unique<TimelineSyncFollower>(this);
    sync_follower_->start();
    // ---- 电平表数据泵转发 ---------------------------------------------------
    // 电平表已内置 DefaultTimeLineToolBar 右缘（库内自挂），33ms 采样拍亦
    // 内置 TimelineAudioBusHost（setLevelPumpSink 注入即启，采样节奏归音频
    // 宿主管；电平泵 33ms 采样拍独立于走带 tick，保持不变）——控制器只注入
    // 转发 sink；非播放拍 host 内部已归零，无需判
    // 播放态。sink 存于 host 对象内部（host 先于本控制器消亡，无悬垂窗口）。
    if (audioBus_) {
        audioBus_->setLevelPumpSink([this](float v) {
            if (timeline_ && timeline_->toolbar)
                timeline_->toolbar->setAudioLevel(v);
        });
    }
}

TimelinePlaybackController::~TimelinePlaybackController() = default;

// ---------------------------------------------------------------------------
// Sync 跟随（2026-12-08 外部时钟从机）：程序化 seek 入口 + 当前播放头读数
// ---------------------------------------------------------------------------
void TimelinePlaybackController::seekTo(std::int64_t us) {
    handleSeekTo(us); // 会话广播 + 音频重锚 + 预览 seekTo + 调度 poke
    // 视图回显补拍：Follower 路径不经适配器 seekRequestedUs 信号（拖动
    // 路径专属），暂停态 tick 停转无人回显——静态调基类直刷播放头（与
    // tick 同款防回环口径；播放态 tick 随后接管，早一拍显示无害）
    if (adapter_) adapter_->setPlayheadFromRuntimeUs(us);
}

std::int64_t TimelinePlaybackController::currentPlayheadUs() const {
    // 双域同 scheduler 时钟 lambda；差异：preview 不判 playing——
    // 暂停态 playheadUs() 返回定格值（SyncFollower 暂停态定位基准）
    if (runtime_ && runtime_->running() && runtime_->playing())
        return runtime_->sessionTimeUs();
    if (preview_)
        return preview_->playheadUs();
    if (runtime_) return runtime_->sessionTimeUs(); // headless：会话读数
    return -1;
}

std::int64_t TimelinePlaybackController::timelineLengthUs() const {
    // 与 tick 到头检查同源口径（TimelineLengthRole=最后片段末端 μs）；
    // 未挂适配器（headless）/空时间轴返回 ≤0 = 调用方不设限
    if (!adapter_) return -1;
    return adapter_->data(QModelIndex(),
                          TimelineRoles::TimelineLengthRole).toLongLong();
}

bool TimelinePlaybackController::isPlaying() const {
    // 本地接管判据：会话播放态单一真值（空格/follower playFrom 都置
    // Playing；预览不独立驱动走带，播放态始终与会话一致）
    return runtime_ && runtime_->playing();
}

// ---------------------------------------------------------------------------
// 程序化播放控制（2026-11-23 headless 集成）：宿主自动起播/外部控制的
// 正式入口，与工具栏点击、OSC /timeline/master/* 命令同源（handle* 直通，
// 状态反馈统一回推）。headless 装配（preview_/audioBus_/timeline_ 全空）
// 下会话广播 + tick + 到头循环检查全链可用。
// ---------------------------------------------------------------------------
void TimelinePlaybackController::play()  { handlePlay(); }
void TimelinePlaybackController::playFrom(std::int64_t us) { handlePlayFrom(us); }
void TimelinePlaybackController::pause() { handlePause(); }
void TimelinePlaybackController::stop()  { handleStop(); }

void TimelinePlaybackController::setLoop(bool on) {
    handleLoop(on); // 模式翻转 + /loop 反馈（与 /loop 命令同源）
}

/**
 * @brief 播放（工具栏点击与外部 /play 命令同源）
 * 函数级注释：会话广播锚点播放 + 本地预览状态机启动 + 40ms tick 启动，
 *            末尾推送播放态反馈（/play /stop）。
 */
void TimelinePlaybackController::handlePlay() {
    handlePlayFrom(-1); // 旧语义：按当前状态续播/定位点
}

/**
 * @brief 起播实现体（2026-12-08 拆分：anchorUs≥0 = 单命令 PLAY@anchor）
 * @param anchorUs 起播锚点；<0 = 按当前状态续播（暂停点/停止态定位点/从头，
 *                 即旧 handlePlay 语义），≥0 = 以该位置为起播锚点原子起播
 *                 （Sync 跟随播放沿专用——根除 seekTo+play 两段式在会话/
 *                 端上的「旧暂停点先跑几帧 → SEEK 落地跳回」瞬态窗）。
 */
void TimelinePlaybackController::handlePlayFrom(std::int64_t anchorUs) {
    // 【Gate 2026-12-07】wait=暂停：武装态下播放键/空格=放行（与常规播放
    // 同一语义——只清武装不另设命令/入口），随后走正常播放链。
    if (gate_armed_) {
        gate_armed_ = false;
        if (gate_timeout_) gate_timeout_->stop();
        publishGateState();
        std::fprintf(stderr, "gate: playback released (arm cleared)\n");
        std::fflush(stderr);
    }
    if (anchorUs >= 0 && runtime_ && runtime_->running())
        runtime_->cmdPlayAt(anchorUs); // 单命令：PLAY 锚定 anchorUs 起播
    else if (runtime_ && runtime_->running())
        runtime_->cmdPlay(); // 广播锚点播放（0 端在线 = no-op）
    if (timeline_ && timeline_->toolbar)
        timeline_->toolbar->setPlaybackState(true); // 按钮态同步（OSC 命令不经动作触发）
    if (preview_) {
        if (anchorUs >= 0)
            preview_->seekTo(anchorUs); // 先定位（Idle/Paused 皆纯定位）
        preview_->play(); // Idle→从头 / Paused→续播（状态机幂等）
        // timeline 音频 bus 起播锚定：位置取双权威当前值——会话播放中
        // 用锚定会话时间（cmdPlay 锚点值），否则预览播放头；显式锚点
        // （Sync 起播）直接用 anchorUs——起播位置唯一真值
        if (audioBus_) {
            std::int64_t t0 = anchorUs;
            if (t0 < 0) {
                if (runtime_ && runtime_->running())
                    t0 = runtime_->sessionTimeUs();
                if (t0 < 0 && preview_) t0 = preview_->playheadUs();
            }
            audioBus_->commandPlay(t0 < 0 ? 0 : t0);
        }
    } else if (audioBus_) {
        // headless（无预览）：音频锚定退会话权威，无会话读数从 0 起
        std::int64_t t0 = anchorUs;
        if (t0 < 0) t0 = runtime_ ? runtime_->sessionTimeUs() : -1;
        audioBus_->commandPlay(t0 < 0 ? 0 : t0);
    }
    if (tick_) tick_->start(static_cast<int>(QtTimeline::kFrameUs / 1000)); // =40ms：帧长=伺服网格拍长，三钟并两（2026-12-11 收尾④；headless：到头检查+控制触发）
    publishPlaybackState();
    // 【v2 接管语义】本地起播（非 Sync 驱动）→ 从机 suspendFollowing
    if (!sync_drive_guard_) emit localTakeoverChanged(true);
}

/**
 * @brief 循环开关（工具栏点击与外部 /loop 命令同源）
 * 函数级注释：记录模式 + 推送 /loop 反馈（工具栏勾选态由调用方/命令链
 *           setLoopState 回显，此处不反向驱动 UI——避免回环）。
 */
void TimelinePlaybackController::handleLoop(bool on) {
    looping_ = on;
    publishLoopState();
}

/**
 * @brief 暂停（工具栏点击与外部 /pause 命令同源）
 * 函数级注释：会话冻结于锚点 + 预览暂停 + tick 停止，末尾推送播放态反馈。
 */
void TimelinePlaybackController::handlePause() {
    if (runtime_ && runtime_->running()) runtime_->cmdPause();
    if (timeline_ && timeline_->toolbar)
        timeline_->toolbar->setPlaybackState(false);
    if (audioBus_) audioBus_->commandPause(); // 停写（下游自然静音）
    if (preview_) preview_->pause();
    if (tick_) tick_->stop();
    publishPlaybackState();
    // 【v2 接管语义】本地暂停（非 Sync 驱动）→ 从机按源态分派（源播放中
    // =脱离跟随不打断；源暂停中=回归跟随对齐态）——follower 侧裁决
    if (!sync_drive_guard_) emit localTakeoverChanged(false);
}

/**
 * @brief 停止（工具栏点击与外部 /stop 命令同源）
 * 函数级注释：会话回 Idle + 预览归零 + tick 停止 + 播放头回显起点，
 *            末尾推送播放态反馈。
 */
void TimelinePlaybackController::handleStop() {
    // 【Gate 2026-12-07】停止 = 撤防（演出从头再来，武装态不跨场保留）
    if (gate_armed_) {
        gate_armed_ = false;
        if (gate_timeout_) gate_timeout_->stop();
        publishGateState();
    }
    if (runtime_ && runtime_->running()) runtime_->cmdStop();
    if (timeline_ && timeline_->toolbar)
        timeline_->toolbar->setPlaybackState(false);
    if (audioBus_) audioBus_->commandStop();
    if (preview_) preview_->stop(); // 归零回 Idle
    if (tick_) tick_->stop();
    // 播放头回显起点（画布 pull 泵检测变化自动重绘首帧；headless 仅状态归零）
    if (adapter_) adapter_->setPlayheadFromRuntimeUs(0);
    publishPlaybackState();
    // 【v2 接管语义】本地停止（非 Sync 驱动）→ 从机按源态分派
    if (!sync_drive_guard_) emit localTakeoverChanged(false);
}

/**
 * @brief 播放态反馈推送（/play /stop /currentFrame）
 * 函数级注释：publishState → StatusContainer 镜像（statusUpdated 出站）。
 *            播放态以本地预览状态机为准（与 handle 双源同步翻转）；
 *            非播放态补发 /currentFrame=0 归零帧（停止/暂停后反馈收敛）。
 */
void TimelinePlaybackController::publishPlaybackState() {
    // 播放态权威：有预览 = 本地预览状态机（GUI，与 handle 双源同步翻转）；
    // headless（无预览）= 下发会话播放态（runtime 未运行恒 false）
    const bool playing = preview_ ? preview_->playing()
                                  : (runtime_ && runtime_->playing());
    auto* bus = GlobalEventBus::instance();
    bus->publishState(address(QStringLiteral("/play")), playing);
    bus->publishState(address(QStringLiteral("/stop")), !playing);
    publishLoopState();
    if (!playing) {
        bus->publishState(address(QStringLiteral("/currentFrame")), 0);
    }
}

/**
 * @brief 循环态反馈推送（/loop → StatusContainer 出站镜像）
 * 函数级注释：与播放态反馈同链（构造初始推送 + handleLoop 翻转时推送）。
 */
void TimelinePlaybackController::publishLoopState() {
    GlobalEventBus::instance()->publishState(
        address(QStringLiteral("/loop")), looping_);
}

// ---------------------------------------------------------------------------
// 【Gate 2026-12-07】门控命令处理：适配器上升沿/外部 OSC 统一入口。
//   jump      直接跳转（不停留）→ handleSeekTo(targetUs)（播放头继续跑）；
//   wait      暂停 + 武装（GO 原地续播；缺省/未知串保守按 wait）。
// 已武装时忽略重复命令（上升沿 echo 防御）；暂停 = handlePause（单源时钟
// 冻结——视频/DMX/OSC/display 全下游自动停，无需逐类型适配）。
// ---------------------------------------------------------------------------
void TimelinePlaybackController::handleGate(const QVariantMap& cfg) {
    const QString mode = cfg.value(QStringLiteral("mode")).toString();
    const qint64 targetUs = cfg.value(QStringLiteral("targetUs")).toLongLong();

    if (mode == QLatin1String("jump")) { // 直接跳转：不停留不武装
        handleSeekTo(targetUs);
        return;
    }
    if (gate_armed_) return; // 已武装：重复上升沿/重复命令忽略

    gate_armed_ = true; // Wait 片段：武装等 GO
    handlePause(); // 时钟冻结（armed 态与手动暂停同状态，语义一致）

    const qint64 timeoutUs = cfg.value(QStringLiteral("timeoutUs")).toLongLong();
    if (timeoutUs > 0 && gate_timeout_)
        gate_timeout_->start(static_cast<int>(timeoutUs / 1000));

    std::fprintf(stderr, "gate: armed (%s) timeout=%lld us\n",
                 mode.toUtf8().constData(),
                 static_cast<long long>(timeoutUs));
    std::fflush(stderr);
    publishGateState();
}

/**
 * @brief seek 全链联动（单源：seekRequestedUs 信号路径与 Gate jump 共用）
 * 函数级注释：会话广播 + 音频 bus 重锚 + 预览 seekTo + 调度线程 poke。
 * Gate/Jump scrub 旁路：武装态外经过（不停留），armed 残留则清除。
 */
void TimelinePlaybackController::handleSeekTo(std::int64_t us) {
    // Gate：seek 即接管（跳离武装点 = 旁路；与手动播放同语义）
    if (gate_armed_) {
        gate_armed_ = false;
        if (gate_timeout_) gate_timeout_->stop();
        publishGateState();
    }
    if (runtime_ && runtime_->running())
        runtime_->cmdSeekToUs(us);
    // timeline 音频 bus：播放中重锚（flush+重定位；暂停态忽略）
    if (audioBus_) audioBus_->commandSeek(us);
    if (preview_) preview_->seekTo(us);
    // 发送调度线程 seek poke（2026-11-22 治本）：暂停态对该
    // 时刻即时求值一帧（旧 updateControlTriggers 同语义），
    // 播放态作下一拍提示
    if (scheduler_) scheduler_->onSeek(us);
}

/**
 * @brief 门控武装态反馈（/gate → StatusContainer 出站镜像）
 * 函数级注释：与播放态反馈同链；true=武装中（播放头停在 Gate 等 GO）。
 */
void TimelinePlaybackController::publishGateState() {
    GlobalEventBus::instance()->publishState(
        address(QStringLiteral("/gate")), gate_armed_);
}

/**
 * @brief OSC 绑定入口（构造期一次）
 * 函数级注释：订阅四个命令地址（单槽分发）+ 播放/停止控件注册到
 *            StatusContainer（地址→控件反查，对齐旧 registerOSCControl
 *            登记语义）+ 推送初始状态（旧 publishCurrentState 语义）。
 */
void TimelinePlaybackController::bindOsc() {
    auto* bus = GlobalEventBus::instance();
    bus->subscribe(address(QStringLiteral("/play")), this,
                   SLOT(onTimelineCommand(GlobalEvent)));
    bus->subscribe(address(QStringLiteral("/pause")), this,
                   SLOT(onTimelineCommand(GlobalEvent)));
    bus->subscribe(address(QStringLiteral("/stop")), this,
                   SLOT(onTimelineCommand(GlobalEvent)));
    bus->subscribe(address(QStringLiteral("/currentFrame")), this,
                   SLOT(onTimelineCommand(GlobalEvent)));
    // 【循环 2026-11-16】/loop 订阅（payload bool；true=循环回零续播）
    bus->subscribe(address(QStringLiteral("/loop")), this,
                   SLOT(onTimelineCommand(GlobalEvent)));
    // 【Gate 2026-12-07】/gate 门控命令（适配器上升沿/外部同址）；无独立
    // /go 命令——放行=播放键/空格（/play，handlePlay 武装态清武装续行）
    bus->subscribe(address(QStringLiteral("/gate")), this,
                   SLOT(onTimelineCommand(GlobalEvent)));
    // 【OSC 地址拖拽】启用工具栏按钮 Ctrl+拖出地址（/play /stop）——
    // 地址入剪贴板 + x-osc-address mime 可落 OSCMessageListWidget 等既有
    // 拖放目标。base 与 address() helper 同源（/timeline/master）。
    if (timeline_ && timeline_->toolbar) {
        timeline_->toolbar->setOscBase(QStringLiteral("/timeline/master"));
    }
    // 控件注册（OSC 出站/入站不依赖控件指针；注册供地址树/反查 UI 使用）
    if (timeline_ && timeline_->toolbar) {
        if (auto* w = timeline_->toolbar->widgetForAction(
                timeline_->toolbar->playAction())) {
            StatusContainer::instance()->registerWidget(
                w, address(QStringLiteral("/play")));
        }
        if (auto* w = timeline_->toolbar->widgetForAction(
                timeline_->toolbar->stopAction())) {
            StatusContainer::instance()->registerWidget(
                w, address(QStringLiteral("/stop")));
        }
        // 【循环 2026-11-16】loop 按钮控件注册（地址树/反查 UI 同口径）
        if (auto* w = timeline_->toolbar->widgetForAction(
                timeline_->toolbar->loopAction())) {
            StatusContainer::instance()->registerWidget(
                w, address(QStringLiteral("/loop")));
        }
    }
    // 初始状态推送（/play=false /stop=true /currentFrame=0）
    publishPlaybackState();
    publishGateState(); // Gate 初始反馈（/gate=false 未武装）
}

/**
 * @brief GlobalEventBus 命令分发入口（/timeline/master/* 订阅槽）
 * @param ev 全局事件（Command 类）
 * 函数级注释：单槽按地址分发；/play payload 缺省或 true = 播放，
 *            false = 停止；/currentFrame payload 为帧号（PAL 25fps），
 *            换算 μs 后走 onSetPlayheadPos（80ms seek 节流内建，拖动
 *            风暴安全）。命令处理后的状态回执由 handle* 内的
 *            publishPlaybackState 统一承担。
 */
void TimelinePlaybackController::onTimelineCommand(const GlobalEvent& ev) {
    if (ev.kind != GlobalEventKind::Command) return;

    if (ev.address == address(QStringLiteral("/play"))) {
        if (!ev.payload.isValid() || ev.payload.toBool()) {
            handlePlay();
        } else {
            handleStop();
        }
        return;
    }
    if (ev.address == address(QStringLiteral("/pause"))) {
        handlePause();
        return;
    }
    if (ev.address == address(QStringLiteral("/stop"))) {
        handleStop();
        return;
    }
    // 【循环 2026-11-16】/loop 命令（payload bool）→ 工具栏勾选态回显
    //（setChecked 不触发 triggered，无回环）+ 状态与 /loop 反馈
    if (ev.address == address(QStringLiteral("/loop"))) {
        const bool on = ev.payload.isValid() ? ev.payload.toBool() : false;
        if (timeline_ && timeline_->toolbar)
            timeline_->toolbar->setLoopState(on);
        handleLoop(on);
        return;
    }
    // 【Gate 2026-12-07】/gate 门控命令（适配器上升沿/外部同址）；无独立
    // /go 命令——放行=播放键/空格（/play，handlePlay 武装态清武装续行）
    if (ev.address == address(QStringLiteral("/gate"))) {
        handleGate(ev.payload.toMap());
        return;
    }
    if (ev.address == address(QStringLiteral("/currentFrame"))) {
        if (!ev.payload.isValid() || !adapter_) return;
        const qint64 frame = ev.payload.toLongLong();
        adapter_->onSetPlayheadPos(
            QtTimeline::framesToUs(static_cast<int>(frame)));
        return;
    }
}

} // namespace ms
