// ============================================================================
//  TimelineSyncFollower —— 外部时钟跟随器（Sync 跟随链最后一环）
//
//  链路：
//    LTC/MTC 音频 → Decoder 节点（TC→内部秒，SyncSharedState.write）
//      → TimeLineAudioBus 节点 0 号 SYNC 入口（shared_ptr 上交 Registry）
//      → 本类 40ms 墙钟网格轮询（沿事件为主路）→ Chase 转译 →
//      TimelinePlaybackController 走带命令
//
//  跟随范式（本地时钟驯服）：走带节奏以本地钟为权威，外部时间码只是
//  参考源——偏差修正按幅度分级，小偏差不传导为画面动作：
//    * 【协议 v3 沿事件】源 write() 内 playing 翻转沿推送直达（onSyncEdge
//      Event 排队落地），轮询降级为兜底（沿基准共享自动去重）：
//    * 播放沿 false→true：首见源 playFrom(裸源位) 对齐；恢复沿 play()
//      定格点直接续播（零 seek 零跳变，与 TimeLine 节点本体范式对齐）；
//      沿后收紧收敛窗（kEdgeReconfirmThresholdUs=40ms）：沿落地延迟 δ 的
//      继承残差不驻留（确认后一次 seek 拉平），防启停单向累积（2026-12-09）；
//    * 停止沿 true→false：原地 pause 零 seek——定格=本地最后渲染位置
//      （v3：A' 拉齐锚退役，跨端定格互差=各端跟随残差 ≤±半帧）；
//    * 拔线（源断开，快照已不可得）：跟随中→即时暂停定格本地，不 seek
//      不跳回；本拍起脱离跟随（detached，本地完全自主）；
//    * 失联（active=false 或 version 心跳静默）：即时暂停定格本地
//      （v3：外推拉齐锚退役；检测窗内多走量 ≤kSyncFailDetectMs=200ms
//      为协议声明误差）；
//    * 源位置跳变沿（播放中相邻 write 位置差 >0.25s）：源端重锚定
//      （快速重启/级联纠偏），立即 playFrom 重锚不等 chase 三闸；
//    * 播放中偏差修正（动作带 + 确认拍 + 静默期三闸，见常量注释）；
//    * 暂停态：本地暂停时位置对齐（外部拖动/定位）；本地播放（用户空格
//      接管）时不拽——定格快照不是走带指令（2026-12-08 拽回 bug 修复）。
//
//  自环安全性：SYNC 出口（时间轴自身状态）误接回入口时，跟随对象=时间轴
//  自己——位置/播放态恒等，沿不翻转、偏差不超阈，永不触发动作。
//
//  诊断：MS_SYNC_FOLLOW_DBG=1 → stderr 打印 chase seek（want/have/diff）。
// ============================================================================
#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>

#include "../../Common/DataTypes/SyncData.h"   // 协议常量+沿事件（失联检测预算单一来源）

namespace ms {

class TimelinePlaybackController;   // 命令面（play/pause/seekTo）

class TimelineSyncFollower : public QObject {
    Q_OBJECT
public:
    /// \param controller 时间轴走带命令面（非拥有；须先于本类析构失效）
    explicit TimelineSyncFollower(TimelinePlaybackController* controller,
                                  QObject* parent = nullptr);
    ~TimelineSyncFollower() override;

    /// 启动轮询（40ms=kSyncSampleBudgetMs 协议采样窗，并经 syncGridNextDelayMs
    /// 对齐墙钟 40ms 公共网格——与六节点从机同批墙钟拍：同一停止沿主时间轴
    /// 与节点同拍发现；poll 每拍滚动重排到网格。轮询在 v3 中降级为兜底：
    /// 沿主路由 SyncSharedState::write 沿事件推送，见 onSyncEdgeEvent）
    void start(int intervalMs = 40);
    void stop();

private slots:
    void poll();
    /// 沿事件落地（write 线程排队转发至此，GUI 线程）：事件=权威沿，
    /// 处理后翻转 last_playing_ 基准 → 轮询下一拍同沿自动去重
    void onSyncEdgeEvent(NodeDataTypes::SyncEdgeEvent ev);

private:
    /// 订阅管理：源句柄变化（连线换源/拔线）时退订旧源、订阅新源
    void updateEdgeSubscription(
        const std::shared_ptr<NodeDataTypes::SyncSharedState>& source);
    /// 沿处理（事件与轮询兜底共用，幂等）：
    /// 起播沿——首见源裸锚对齐；恢复沿 play() 定格续播（零 seek 零跳变）
    void handleSourceStarted(bool firstSeen, double sourcePosSec, qint64 nowMs);
    /// 停止沿——原地 pause 零 seek（v3：定格=本地最后渲染位置，A' 拉齐
    /// seek 退役；跨端定格互差=各端跟随残差 ±半帧，构造性一致）
    void handleSourceStopped(qint64 nowMs);

    /// Chase 裁决：连续确认拍数足够且过了静默期才 seek（阈值按走带态分级；
    /// 静默期只属于真 seek——沿路径 play()/pause() 不预设 last_seek_ms_）
    void chaseToIfConfirmed(std::int64_t wantUs, std::int64_t haveUs,
                            qint64 nowMs, std::int64_t thresholdUs);

    TimelinePlaybackController* controller_ = nullptr;
    QTimer*  timer_            = nullptr;
    /// 沿事件订阅：当前订阅的源句柄（连线换源时退订/重订）+ 订阅 id
    std::shared_ptr<NodeDataTypes::SyncSharedState> subscribed_source_;
    quint64 edge_listener_id_  = 0;
    bool     had_source_       = false;  ///< 上一拍是否见活跃源（沿检测）
    bool     last_playing_     = false;  ///< 上一拍外部播放态（沿检测）
    quint64  last_version_     = 0;      ///< 上一拍快照版本（心跳检测）
    qint64   last_version_ms_  = 0;      ///< 版本最近变化时刻（心跳基准）
    qint64   last_seek_ms_     = 0;      ///< 上次 chase seek 时刻（静默期基准）
    int      over_streak_      = 0;      ///< 偏差连续超阈拍数（确认防毛刺）
    /// 【2026-12-08 源位置跳变沿】上拍源发布位置基准（重锚沿判据）：
    /// 停止/起播沿靠 playing 位翻转，但「停止→快速重启」若 false 态未被
    /// 轮询观察到（两沿同落 40ms 采样拍间）或停止+重启落在心跳失联窗内，
    /// playing 位恒 true = 无沿——只能靠位置跳变沿识别重锚。
    bool     has_src_position_      = false;  ///< 已有源位置基准（断源/暂停沿复位）
    double   last_src_position_sec_ = 0.0;    ///< 上拍源发布位置（跳变判据基准）
    /// 【2026-12-09 沿后残差收敛】起播沿后收紧判定窗开关：沿事件落地延迟
    /// δ（10-40ms）期间本地播放头继续走——停止沿定格点=源位+δ（单向超
    /// 前），恢复沿定格续播完整继承；200ms 动作带内 chase 永不纠 → 每次
    /// 启停单向累积（实测「Audio Bus 控主 timeline 恒超前」根因）。沿后
    /// 置位，poll 以 kEdgeReconfirmThresholdUs 窄阈判定，**连续
    /// kConfirmPolls 拍回阈内才撤销**（单拍波动撤销=首版失效根因：
    /// 80-120ms 残差任一拍波动回 40 内即撤销、继续驻留），窗限
    /// kEdgeReconfirmWindowMs 到期强制回归稳态带（真常量偏移场景豁免）。
    bool     edge_reconfirm_pending_ = false;
    int      in_band_streak_         = 0;     ///< 收紧窗内连续回阈拍数（撤销防抖）
    qint64   edge_reconfirm_deadline_ms_ = 0; ///< 收紧窗截止时刻（墙钟 ms）

    /// 【2026-12-08 范式修正】动作带分级（本地时钟驯服范式）：
    ///
    /// * 播放态 kPlayChaseThresholdUs（200ms ≈ 5 帧 @25fps）：走带节奏
    ///   以本地时钟为权威——稳态外推差、LTC 链路常量偏移、缓漂（≤200ms）
    ///   一律不拽跳，播放头按本地节奏平滑走（外部时间码只是参考源，
    ///   不传导为画面动作）；只有外部真实跳位（回跳/前跳/重启）超带
    ///   才确认后一次 seek 拉平。同源时钟稳态偏差 ≈0，晶振频差（±50ppm）
    ///   每分钟仅漂 ±3ms，200ms 带内数小时不触发。
    /// * 暂停态 kPauseChaseThresholdUs（50ms ≈ 1 帧）：外部定位/拖动
    ///   是显式操作，位置跟随保持灵敏。
    static constexpr qint64 kPlayChaseThresholdUs  = 200'000;
    static constexpr qint64 kPauseChaseThresholdUs = 50'000;
    /// 【2026-12-09 沿后收紧收敛窗】起播沿后首窗的临时阈值（40ms=协议采样
    /// 窗 kSyncSampleBudgetMs，与节点从机纠偏死区同口径）：恢复沿继承的
    /// 沿落地延迟残差 δ（10-40ms）在此阈内被吸收（不动作），>40ms 的累积
    /// 残差经确认拍后一次 seek 拉平——收敛完成后回归 kPlayChaseThresholdUs
    /// 稳态手感。只作用于沿后首窗，不改变 200ms 动作带的常量偏移豁免语义。
    static constexpr qint64 kEdgeReconfirmThresholdUs = 40'000;
    /// 收紧窗时限（ms，自沿落地起算）：确认拍(2×40ms) + 兑现 seek 静默期
    /// (500ms) + 回阈确认(2拍) ≈ 700ms 内可完成收敛；1.5s 足够并兜底
    /// 「LTC 链路常量偏移」等设计内豁免场景——窗限到期强制回归稳态
    /// 200ms 带，防窄阈判定把常量偏移反复 seek（恢复 12-08 豁免语义）。
    static constexpr qint64 kEdgeReconfirmWindowMs    = 1500;
    /// 偏差确认拍数：连续 N 拍超阈才 seek——单拍毛刺（LTC 解码延迟抖动）
    /// 零动作；N×40ms ≈ 80ms 确认窗，真实跳位延迟可控
    static constexpr int     kConfirmPolls      = 2;
    /// seek 后静默期（ms）：刚全链 seek 过（音频 flush 重锚 + 视频解码
    /// 回退重定位），解码链需要恢复窗——期间一律不再 chase。LTC 回退
    /// 排空期（队列残留旧帧把 want 往旧位置拉的瞬态）被整段跳过，
    /// 根除「回跳几次后 seek 风暴 → 画面卡 + 音频断」。
    static constexpr qint64 kSeekQuietMs        = 500;
    /// 【2026-12-08 心跳失联检测】快照 version 静默窗（ms）：引用协议常量
    /// kSyncFailDetectMs(200) - kSyncSampleBudgetMs(40) = 160ms——失联
    /// 检测延迟与协议头误差声明严格一致（单一来源）。源播放期每帧 write
    /// （version 自增，33~40ms 一拍），静默超窗=源已停止/断流——跟随端
    /// 不必等解码器侧 watchdog（LTC 500ms）落 active，即判失联即时定格。
    /// 窗值 > 源帧间隔×3（25fps=40ms/帧），偶发单帧解不出不误判。
    /// **注意**：失联检测存在物理下限——静默只能事后确认，无法瞬时；
    /// 若需更快的停止响应，须由源端在停止时显式 write(playing=false)（沿即停）。
    static constexpr qint64 kSourceSilenceMs =
        NodeDataTypes::kSyncFailDetectMs - NodeDataTypes::kSyncSampleBudgetMs;
    /// 【2026-12-08 源位置跳变沿阈值】源播放中相邻 write 的位置差超过此值
    /// =源端重锚定（快速重启回 0/级联上级纠偏），立即 playFrom 原子重锚，
    /// 不等 chase 三闸（200ms 带 + 2 确认拍 + 500ms 静默期合计 ~550ms 的
    /// 「先跑一段再跳回」瞬态窗的根）。0.25s ≈ 正常切片步进（40ms）×6，
    /// 正常推进与小纠偏不触发。
    static constexpr double  kSourceJumpSec     = 0.25;
};

} // namespace ms
