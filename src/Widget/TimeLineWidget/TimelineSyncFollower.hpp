// ============================================================================
//  TimelineSyncFollower —— 外部时钟跟随器（Sync 跟随链最后一环）
//
//  链路（v2）：
//    LTC/MTC 音频 → Decoder 节点（TC→内部秒，SyncSharedState.write）
//      → TimeLineAudioBus 节点 0 号 SYNC 入口（shared_ptr 上交 Registry）
//      → 本类 40ms 轮询源句柄变化（resolve/attach/detach）→
//      SyncFollowerBase 决策（命令去重/失联守卫/伺服律）→
//      TimelinePlaybackController 走带命令
//
//  v2 跟随范式（SyncData v2 Clocked 伺服从机）：决策全部下沉基类
//  SyncFollowerBase（(term,seq) 幂等去重、40ms 网格拍、失联静默守卫
//  160ms、±0.5 帧保持带/Slew/Step/Seek 伺服律、applyPlay 拒收重试），
//  本类只装配四命令动作 + 源句柄接线：
//    * applyPlay：playFrom(qint64(positionSec*1e6))——PLAY@us 单命令原子
//      起播（2026-12-08 起播原子化入口，勿用 seekTo+play 两段式）；
//      主时间轴无媒体 EOF，恒接受；
//    * applyStop：pause() 原地定格（12-09 定格语义：零 seek）；播放头与
//      命令权威位差 >1 帧补一次 seekTo 对齐定格点（防御）；
//    * applyLocate：seekTo 忠实对齐（暂停态灵敏定位）；
//    * applyCorrection：Step/Seek → seekTo（Step 从机侧限频 ≥200ms +
//      无操作守卫 1 帧容差；2026-12-11 方案 A 放行 Step，消除 20~80ms
//      纠偏真空带）；Slew → 不动作（会话时钟不支持变速）。
//
//  接管语义（12-08 拽回修复 / 12-09 定格语义忠实映射）：
//    * 本地接管：用户播放/暂停/停止（handlePlay/From/Pause/Stop 末尾按
//      「非 Sync 驱动」emit localTakeoverChanged）→ suspendFollowing/
//      resumeFollowing（基类接管语义：命令消费暂停但 (term,seq) 水位照常
//      推进；拦截白名单 Play 放行并自动 resume——本地播放中源恢复=重新
//      跟随，v1 恢复沿语义；Stop/Locate 拦截只推水位=接管中源停不打断
//      本地播放，12-08 语义自动成立）；
//    * Sync 驱动路径经 setSyncDriveGuard 置位控制器 guard 布尔（同 GUI
//      线程同步调用，可靠）——命令回显不触发 localTakeoverChanged。
//
//  自环安全性：SYNC 出口（时间轴自身状态）误接回入口时，跟随对象=时间轴
//  自己——v2 下成立原因：命令回声经 (term,seq) 幂等去重天然丢弃；committed
//  恒等于命令位 → applyPlay 零定位（基类 Play 对齐 committed 后 playFrom
//  幂等）；伺服 err = 权威外推 − committed 恒 ≈0，永不超保持带，无纠偏
//  动作。v1 沿方案靠「位置/播放态恒等、沿不翻转」成立；v2 在命令层+伺服
//  层双重幂等，安全性更强。
//
//  对外接口不变：构造签名 + start(intervalMs)/stop()（TimelinePlayback
//  Controller.cpp 装配点零改动）。timer_ 现仅承担源句柄轮询（Registry 读
//  侧是无推送的会合点），跟随节拍/失联守卫/伺服全部在基类 40ms 网格拍。
// ============================================================================
#pragma once

#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QTimer>
#include <memory>

#include "../../Common/DataTypes/Sync/SyncFollowerAdapter.h"

namespace NodeDataTypes {
class SyncSharedState;   // v1 快照源句柄（成员仅持 shared_ptr，前置即可）
}

namespace ms {

class TimelinePlaybackController;   // 命令面（play/pause/seekTo/playFrom）

class TimelineSyncFollower : public QObject {
    Q_OBJECT
public:
    /// \param controller 时间轴走带命令面（非拥有；须先于本类析构失效）
    explicit TimelineSyncFollower(TimelinePlaybackController* controller,
                                  QObject* parent = nullptr);
    ~TimelineSyncFollower() override;

    /// 启动源句柄轮询（40ms=kSyncSampleBudgetMs 协议采样窗，经
    /// syncGridNextDelayMs 对齐公共网格）。v2 起轮询只负责「Registry 读侧
    /// 源句柄变化 → resolve/attach/detach」；命令订阅/去重/失联守卫/伺服
    /// 全部在 SyncFollowerBase 的 40ms 网格拍内。
    void start(int intervalMs = 40);
    void stop();

private slots:
    /// 源句柄检测拍：外部时钟源句柄变化（连线换源/拔线）→ detach 旧通道、
    /// resolve(v1Source.get()) 新通道 attach（指针键控，R1 教训：换源必须
    /// 重新 resolve+attach）
    void poll();

private:
    /// v2 四命令装配（构造期一次，链式）
    void assembleFollower();

    TimelinePlaybackController* controller_ = nullptr;
    QTimer*  timer_            = nullptr;
    /// 网格对齐单调钟（与基类 SyncFollowerBase::m_gridClock 同历元——
    /// QElapsedTimer 参考点进程内全局一致；2026-12-11 收尾①：替换
    /// QDateTime 墙钟历元，poll 相位与伺服网格拍对齐）
    QElapsedTimer grid_clock_;
    /// Step 纠偏从机侧限频时间戳（单调钟 ms；基类只给 Seek 限频，Step 档
    /// 在 err 停留 (1,2] 帧时每 40ms 拍重发——2026-12-11 收尾③方案 A）
    qint64 m_lastStepMs = 0;
    /// 【v2 Clocked 伺服从机】决策全在基类；本类只装配动作
    std::unique_ptr<NodeDataTypes::syncv2::SyncFollowerAdapter> follower_;
    /// 当前 resolve 的源句柄（轮询比较基准；共享句柄判等即通道身份）
    std::shared_ptr<NodeDataTypes::SyncSharedState> subscribed_source_;
};

} // namespace ms
