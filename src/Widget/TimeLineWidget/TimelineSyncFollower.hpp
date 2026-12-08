// ============================================================================
//  TimelineSyncFollower —— 外部时钟跟随器（Sync 跟随链最后一环）
//
//  链路：
//    LTC/MTC 音频 → Decoder 节点（TC→内部秒，SyncSharedState.write）
//      → TimeLineAudioBus 节点 0 号 SYNC 入口（shared_ptr 上交 Registry）
//      → 本类 33ms 轮询 → Chase 转译 → TimelinePlaybackController 走带命令
//
//  跟随范式（本地时钟驯服）：走带节奏以本地钟为权威，外部时间码只是
//  参考源——偏差修正按幅度分级，小偏差不传导为画面动作：
//    * 无源/失联（SyncState.active=false，LTC watchdog 落）：播放沿→暂停；
//    * 播放沿 false→true：playFrom(外部位置) 单命令原子起播（seekTo+play
//      两段式在端上有「旧暂停点先跑几帧→SEEK 落地跳回」瞬态窗，已废弃）；
//    * 播放中偏差修正（动作带 + 确认拍 + 静默期三闸，见常量注释）；
//    * 暂停态：位置跟随（外部拖动/定位对齐，同确认+静默机制）。
//
//  自环安全性：SYNC 出口（时间轴自身状态）误接回入口时，跟随对象=时间轴
//  自己——位置/播放态恒等，沿不翻转、偏差不超阈，永不触发动作。
//
//  诊断：MS_SYNC_FOLLOW_DBG=1 → stderr 打印 chase seek（want/have/diff）。
// ============================================================================
#pragma once

#include <QObject>
#include <QTimer>

namespace ms {

class TimelinePlaybackController;   // 命令面（play/pause/seekTo）

class TimelineSyncFollower : public QObject {
    Q_OBJECT
public:
    /// \param controller 时间轴走带命令面（非拥有；须先于本类析构失效）
    explicit TimelineSyncFollower(TimelinePlaybackController* controller,
                                  QObject* parent = nullptr);

    /// 启动轮询（33ms ≈ 30fps 检查拍；LTC 帧率 ≤30fps，拍率高一个量级足够）
    void start(int intervalMs = 33);
    void stop();

private slots:
    void poll();

private:
    /// Chase 裁决：连续确认拍数足够且过了静默期才 seek（阈值按走带态分级）
    void chaseToIfConfirmed(std::int64_t wantUs, std::int64_t haveUs,
                            qint64 nowMs, std::int64_t thresholdUs);

    TimelinePlaybackController* controller_ = nullptr;
    QTimer*  timer_            = nullptr;
    bool     had_source_       = false;  ///< 上一拍是否见活跃源（沿检测）
    bool     last_playing_     = false;  ///< 上一拍外部播放态（沿检测）
    qint64   last_seek_ms_     = 0;      ///< 上次 chase seek 时刻（静默期基准）
    int      over_streak_      = 0;      ///< 偏差连续超阈拍数（确认防毛刺）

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
    /// 偏差确认拍数：连续 N 拍超阈才 seek——单拍毛刺（LTC 解码延迟抖动）
    /// 零动作；N×33ms ≈ 66ms 确认窗，真实跳位延迟可控
    static constexpr int     kConfirmPolls      = 2;
    /// seek 后静默期（ms）：刚全链 seek 过（音频 flush 重锚 + 视频解码
    /// 回退重定位），解码链需要恢复窗——期间一律不再 chase。LTC 回退
    /// 排空期（队列残留旧帧把 want 往旧位置拉的瞬态）被整段跳过，
    /// 根除「回跳几次后 seek 风暴 → 画面卡 + 音频断」。
    static constexpr qint64 kSeekQuietMs        = 500;
};

} // namespace ms
