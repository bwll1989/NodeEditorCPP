// ============================================================================
//  TimelinePlaybackController — 时间轴播放总控
// ============================================================================
// 职责：工具栏播放三动作与外部 OSC 命令（/timeline/master/*）同源驱动的
// 播放状态机——下发会话广播（runtime）+ 本地预览状态机（preview）+
// timeline 音频 bus（audioBus）+ 40ms tick 播放头回显 + seek 全链联动 +
// 电平表数据泵转发（audioBus 33ms 采样拍 → toolbar 电平显示）+ 播放态/
// 帧号出站反馈（GlobalEventBus → StatusContainer 镜像 → OSC/MQTT/WS 出站）。
//
// 依赖全部为非拥有指针（Deps 包一次注入，逐指针允许 null，各 handle 逐
// 空判）；40ms tick 定时器自持（父=本类，随控制器级联销毁）；OSC 订阅
// receiver=本控制器（QObject 连接随析构自动断开）。构造时序约束：依赖
// 子系统须全部就绪（MainWindow 中 msAudioBusHost_->start() 之后注入）。
// ============================================================================
#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>

class BaseTimelineWidget;   // TimeLineBase（时间轴视图；全局命名空间）
struct GlobalEvent;         // GlobalEventBus 事件（全局命名空间；const& 传参，前置即可）

namespace ms {

class MsRuntimeBridge;          // 下发运行时桥（PIMPL 隔离 C++20）
class PreviewRenderer;          // 本地预览渲染器（状态机）
class QtTimelineModelAdapter;   // Scene↔帧模型适配器
class TimelineAudioBusHost;     // timeline 混音写入宿主（非 QObject）
class PlaybackSendScheduler;    // 时敏指令发送调度线程（SendScheduler.hpp）
class TimelineSyncFollower;     // 外部时钟跟随器（Sync 跟随链，SyncFollower 同目录）

class TimelinePlaybackController : public QObject {
    Q_OBJECT
public:
    /// 非拥有依赖包（构造期一次注入；聚合初始化顺序即成员声明顺序）
    struct Deps {
        MsRuntimeBridge* runtime = nullptr;         // 下发运行时桥
        PreviewRenderer* preview = nullptr;         // 本地预览状态机
        TimelineAudioBusHost* audioBus = nullptr;   // timeline 音频 bus 宿主
        QtTimelineModelAdapter* adapter = nullptr;  // Scene↔帧模型适配器
        BaseTimelineWidget* timeline = nullptr;     // 时间轴视图（取 toolbar）
    };

    explicit TimelinePlaybackController(const Deps& deps, QObject* parent = nullptr);
    ~TimelinePlaybackController() override;

public Q_SLOTS:
    /// GlobalEventBus 命令分发入口（/timeline/master/* 订阅槽；旧
    /// TimeLineToolBar::onGlobalEvent 同构：单槽按地址分发 + 回执反馈）
    void onTimelineCommand(const GlobalEvent& ev);

    // ---- 程序化播放控制（2026-11-23 headless 集成）--------------------------
    // 与工具栏/OSC 命令同源（handle* 直通）；宿主（Merge-Link Runtime 无界面，
    // 加载后只下发不起播）经此或 /timeline/master/* OSC 命令驱动回放。
    // preview_/audioBus_/timeline_ 允许为 null——headless 装配（无预览/
    // 无音频总线/无时间轴视图）下全链可用。
    /// 播放：会话锚点广播 + tick 启动（有预览时含预览/音频锚定）
    void play();
    /// 暂停：会话冻结 + tick 停止
    void pause();
    /// 停止：会话回 Idle + 播放头回零
    void stop();
    /// 循环开关（到头回零续播而非停止；反馈 /loop）
    void setLoop(bool on);
    /// 当前循环模式
    bool looping() const { return looping_; }

    // ---- Sync 跟随（2026-12-08 外部时钟从机，TimelineSyncFollower 用）------
    /// seek 全链联动的程序化入口（Gate jump/拖动路径同源）：会话广播+音频
    /// bus 重锚+预览 seekTo+调度线程 poke；暂停态补视图播放头回显
    ///（setPlayheadFromRuntimeUs 静态调基类，防 seek 信号回环）。
    void seekTo(std::int64_t us);
    /// 【2026-12-08 Sync 起播原子化】从指定位置起播（单命令语义）：
    /// 会话直接以 us 为起播锚点广播 PLAY@us（不再 seekTo+play 两段式——
    /// 两段式在会话/端上存在「先按旧暂停点续播、SEEK 落地才跳回」的
    /// 瞬态窗，外部时钟重启跟随 3 帧前跑实锤）；预览先定位后续播、
    /// 音频 bus 直接锚 us 起播。TimelineSyncFollower 播放沿专用入口。
    void playFrom(std::int64_t us);
    /// 当前播放头（μs）：会话播放优先（对齐时钟），预览状态机退路；
    /// 都不在播返回 -1——与 scheduler_ 时钟 lambda 同源口径
    std::int64_t currentPlayheadUs() const;
    /// 时间轴总长（μs，TimelineLengthRole=最后片段末端；≤0=空时间轴不设限）
    /// ——tick 到头检查用（回零续播/停止判据；曾经的 SyncFollower A' 拉齐
    /// 锚钳界用途已随 v3 沿事件推送退役），与 tick 到头检查同源口径
    std::int64_t timelineLengthUs() const;
    /// 【2026-12-08 本地接管判据】本地会话是否处于播放态——follower 用于
    /// 区分「跟随驱动」与「用户主动播放」：外部源暂停定格期间用户按空格
    /// 起播=本地接管走带，follower 不得用定格 want 强拽（拽回=空格起播
    /// 「跑三帧再跳回」实锤根因）；源恢复播放沿自然重新接管。
    bool isPlaying() const;

    /// 【v2 Sync 驱动守卫】TimelineSyncFollower 调用本控制器命令前经此置位
    ///（同 GUI 线程同步调用，guard 可靠）：guard 置位期间 handle* 末尾不
    /// emit localTakeoverChanged——Sync 驱动的走带命令回显不触发从机接管
    /// 判定（否则 applyPlay 的 playFrom 会被当成用户接管自挂起）。
    void setSyncDriveGuard(bool on) { sync_drive_guard_ = on; }

private:
    /// 播放（工具栏点击与外部 /play 命令同源）：会话广播 + 本地预览 + tick 启动
    void handlePlay();
    /// 起播实现体（anchorUs<0 = 按当前状态续播/定位点，即旧 handlePlay
    /// 语义；anchorUs≥0 = PLAY@anchorUs 单命令起播，Sync 跟随播放沿用）
    void handlePlayFrom(std::int64_t anchorUs);
    /// 暂停（同上双源）：会话冻结 + 预览暂停 + tick 停止
    void handlePause();
    /// 停止（同上双源）：会话回 Idle + 预览归零 + 播放头回显起点
    void handleStop();
    /// 【循环 2026-11-16】loop 开关（工具栏点击与外部 /loop 命令同源）：
    /// 状态翻转 + /loop 反馈；生效点在 40ms tick 到头检查（回零续播/停止）。
    void handleLoop(bool on);
    /// 播放态反馈推送（/play /stop /currentFrame → StatusContainer 出站镜像）
    void publishPlaybackState();
    /// 循环态反馈推送（/loop → StatusContainer 出站镜像；含构造初始推送）
    void publishLoopState();
    /// OSC 绑定入口：订阅命令地址 + 注册控件 + 推送初始状态（构造期一次）
    void bindOsc();
    /// 地址拼装："/timeline/master" + rel（rel 带不带首 '/' 皆可）
    static QString address(const QString& rel);

    // ---- Gate 流控（2026-12-07；Wait/Jump 拆分版）---------------------------
    /// 适配器上升沿/外部命令统一入口（/timeline/master/gate 订阅，payload
    /// QVariantMap{mode,targetUs,timeoutUs}）：
    ///   * mode=jump  Jump 片段：不停留，handleSeekTo(targetUs) 直跳 marker；
    ///   * mode=wait（Wait 片段，缺省/未知串同此）：暂停+武装——wait 就是
    ///     暂停（handlePause 同一冻结语义），播放键/空格（handlePlay 首行
    ///     清武装）即原地续行，无独立 GO 命令/按键。
    /// 已武装时重复命令忽略（上升沿 echo 防御）。
    void handleGate(const QVariantMap& cfg);
    /// seek 全链联动（会话广播 + 音频 bus 重锚 + 预览 seekTo + 调度线程
    /// poke）——seekRequestedUs 信号路径与 Jump 片段共用（单源）。
    void handleSeekTo(std::int64_t us);
    /// 门控武装态反馈（/gate → StatusContainer 出站镜像；含构造初始推送）
    void publishGateState();

    // ---- 非拥有依赖（Deps 拆平存持）----
    MsRuntimeBridge* runtime_ = nullptr;
    PreviewRenderer* preview_ = nullptr;
    TimelineAudioBusHost* audioBus_ = nullptr;
    QtTimelineModelAdapter* adapter_ = nullptr;
    BaseTimelineWidget* timeline_ = nullptr;

    QTimer* tick_ = nullptr; ///< 40ms 播放期 tick（=帧长=伺服网格拍长；播放头回显 + /currentFrame 反馈）
                             ///  【2026-11-22 治本后】仅剩镜像职责：回显视图/
                             ///  画布跟随/帧号反馈/到头循环检查——逐帧发送已
                             ///  由 scheduler_ 独立线程直读主时钟承担

    bool looping_ = false; ///< 循环模式（2026-11-16）：到头回零续播而非停止

    /// 【v2 Sync 驱动守卫】置位见 setSyncDriveGuard
    bool sync_drive_guard_ = false;

Q_SIGNALS:
    /// 【v2】40ms tick 播放头回显（仅播放中、us≥0）——TimelineSyncFollower
    /// 连接为 reportEnginePosition 挂点（committed 与播放头读数同源推进）
    void playheadTickUs(std::int64_t us);
    /// 【v2 接管语义】本地走带（非 Sync 驱动）变化：true=用户本地起播/
    /// 走带（suspendFollowing——12-08 定格快照不是走带指令）；false=用户
    /// 本地停/暂停（按源态分派 suspend/resume，follower 侧裁决）。Sync
    /// 驱动路径经 sync_drive_guard_ 抑制不发射。
    void localTakeoverChanged(bool playing);

private:
    // ---- Gate 流控状态（2026-12-07；Wait/Jump 拆分版）------------------------
    bool    gate_armed_   = false;   ///< 武装（播放头停在 Wait 点；= 暂停态）
    QTimer* gate_timeout_ = nullptr; ///< 防呆超时（单发；到点=handlePlay 自动放行）

    /// 时敏指令发送调度线程（2026-11-22 治本）：Mapping/Artnet 逐帧发送
    /// 独立线程；时钟源=本控制器注入的双域 lambda（会话播放优先，预览退
    /// 路）。拥有（析构先于依赖指针失效——本类析构时 runtime_/preview_/
    /// adapter_ 仍有效，线程停后无悬垂；完整类型在 cpp，=default 析构在
    /// cpp 定义）。
    std::unique_ptr<PlaybackSendScheduler> scheduler_;

    /// 外部时钟跟随器（2026-12-08 Sync 跟随链）：40ms 墙钟网格轮询 Registry
    /// 外部时钟源（LTC/MTC → SyncData → 节点 SYNC 入口上交）→ Chase 转译
    /// 驱动本控制器走带（v3 起沿事件推送为主路，轮询降级兜底）。
    /// 拥有（构造启动/析构自停；无源=空转休眠零动作）。
    std::unique_ptr<TimelineSyncFollower> sync_follower_;
};

} // namespace ms
