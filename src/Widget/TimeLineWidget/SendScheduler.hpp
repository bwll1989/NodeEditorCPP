// ============================================================================
//  SendScheduler.hpp —— 时敏指令发送调度线程（2026-11-22 治本落地）
// ============================================================================
// 背景（GUI 饥饿丢发 bug 的治本）：Mapping（逐帧表达式求值发 OSC）与
// Artnet（逐帧解码 DMX 视频写状态表）是"每帧一次"语义的时敏发送——旧
// 实现挂在适配器 onPlayheadAdvanced 虚钩子（GUI 33ms tick 采样驱动），
// GUI 忙时 tick 派发推迟 → 发送"晚"（9df35f3e 补帧只保"不丢"）；且发送
// 合约分散在片段模型（QJSEngine/FFmpeg 与界面耦合）。
//
// 【2026-12-07 Curve 并入】曲线片段（Clips/Curve 移植）与 Mapping 同构
// 逐帧发送：[st,en] 双闭、帧域去重、fraction 取曲线位置（弧长样本表二分
// 插值）、$percent/$frame/$x/$y/$z 注入求值（表达式空 = List [x,y,z]）。
//
// 本类把发送执行独立成专用线程（快照交接，GUI 零阻塞）：
//   * 时钟：构造注入 ClockFn（controller 装配：会话播放优先 sessionTimeUs，
//     否则预览 playheadUs——两者均线程安全；非播放返回 -1）。调度循环每拍
//     现算，无 play/pause/stop 命令协议（时钟有无读数即播放态；播放状态机
//     仍在 GUI controller）；
//   * 节奏：wait_until(min(下一帧格边界, now+5ms))——帧格边界（PAL 25fps
//     = 20ms + k·40ms 网格）醒 = 帧时距内零误差；命令响应（快照/seek poke）
//     ≤5ms。播放期 timeBeginPeriod(1) 压 Windows 15.6ms 时钟中断，停止期
//     timeEndPeriod(1) 归还；
//   * 补帧：上帧→当前帧跨过的每帧补发（cap：Mapping 120 / Artnet 8——
//     每帧 seek+decode 成本高），语义与 9df35f3e 逐位同源；
//   * seek poke：onSeek(us)（视图拖播放头/OSC 跳转，controller 装配）——
//     暂停态即时求值一帧（旧 updateControlTriggers 同语义），播放态作
//     下一拍提示；
//   * 快照：installSnapshot（GUI 线程全量换血，纯值数据）——worker 采纳
//     时撤销旧 Artnet 状态表桶（新配置下一拍重推，旧口径）；DMX 解码器按
//     文件路径缓存跨快照复用；
//   * QJSEngine：worker 线程私有一份（run() 内创建——QObject 亲和当前
//     线程；PI/E 全局注入一次，$percent/$frame 每帧注入）——多序列共享，
//     快照换血不重建。
//
// 线程安全前提（已逐一验证）：ClockFn 读数（MsRuntimeBridge 纯计算 /
// PreviewRenderer playhead_mutex_ 纯函数）、StatusContainer::parseOSC
//（0140db0a 修复：锁内定稿锁外 emit）、ArtnetService 状态表（mInputMutex，
// 50Hz 发送泵独立线程）。Control 片段上升沿不走本线程（GUI 保留——跳变
// 语义无逐帧要求，见适配器 updateControlTriggers）。
// ============================================================================

#pragma once

#include <cstdint>
#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <QString>
#include <QJSValue>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
} // FFmpeg include 路径 = 根 CMakeLists 全局 include_directories（插件同源）

namespace ms {

class PlaybackSendScheduler {
public:
    // ---- 快照数据（GUI 线程构建；worker 只读；纯值自持）-------------------
    /// Mapping/Curve 共用单条消息（clip_data messages 表条目镜像；value
    /// 持久化即表达式原文，求值在 worker）
    struct MappingEntry {
        QString address;     ///< OSC 地址
        QString type;        ///< 控件类型（"Int"/"Float"/"String"）
        QString expression;  ///< 表达式原文
    };
    /// Mapping 序列：区间 [start, end] 双闭（旧 MappingClipModel 口径）
    struct MappingSeq {
        std::int64_t start_us = 0;
        std::int64_t end_us   = 0;
        std::vector<MappingEntry> entries;
    };
    /// Curve 序列：区间 [start, end] 双闭（Mapping 同口径）。曲线以控制点
    /// 传递（worker 快照采纳时构建弧长样本表——主程序源不含插件目录源码
    ///（2026-11-13 彻底解耦铁律），向心 Catmull-Rom 算法在 SendScheduler.cpp
    /// 内逐位同源复刻 src/Clips/Curve/CurvePath.cpp，改动两侧须同步）。
    /// points 空 = 默认曲线（fromJson → resetToDefault 同语义）。
    /// 【2026-12-07 三维分化】dim：曲线输出维度（1=Curve1D 函数
    /// y=f(progress) Fritsch-Carlson 单调插值，输出单值注入 $value；
    /// 2=Curve2D XY 平面（z 恒 0）注入 $x/$y；3=Curve3D 三维轨迹现状）。
    /// 三型数据同格式存储（points/closed/messages），仅求值投影不同。
    struct CurveSeq {
        std::int64_t start_us = 0;
        std::int64_t end_us   = 0;
        int dim = 3;                              ///< 输出维度 1/2/3
        std::vector<std::array<float, 3>> points; ///< 控制点 [x,y,z]
        bool closed = false;                      ///< 闭合曲线
        std::vector<MappingEntry> entries;        ///< OSC 消息（$x/$y/$z 注入）
    };
    /// Artnet 序列：区间 [start, end) 前闭后开（库时间约定）；owner 为
    /// 状态表桶令牌（ArtnetService::updateFrame/releaseOwner 的 void* 键
    /// ——快照持有 shared_ptr 保活，地址唯一稳定）
    struct ArtnetSeq {
        std::int64_t start_us = 0;
        std::int64_t end_us   = 0;
        QString file;             ///< DMX 视频媒体库相对路径
        QString host;             ///< 目标主机（广播）
        int start_universe  = 0;  ///< 回放起始域
        std::shared_ptr<void> owner; ///< 状态表桶令牌（非空才发送）
    };
    /// 全量快照（适配器在装载/编辑漏斗构建；installSnapshot 换血）
    struct Snapshot {
        std::vector<MappingSeq> mappings;
        std::vector<ArtnetSeq>  artnets;
        std::vector<CurveSeq>   curves;
    };

    /// 时钟源：返回当前播放头 μs；会话与预览都不在播返回 -1（= 空闲）。
    /// 线程安全（controller 注入双域：会话 playing → sessionTimeUs()，
    /// 否则预览 playing → playheadUs()——纯函数）。
    using ClockFn = std::function<std::int64_t()>;

    explicit PlaybackSendScheduler(ClockFn clock);
    /// 停线程（置退出 + 唤醒 + join）；join 后撤销本调度器名下全部
    /// Artnet 状态表桶（快照 owner 令牌集中释放）+ 释放解码器缓存。
    ~PlaybackSendScheduler();

    PlaybackSendScheduler(const PlaybackSendScheduler&)            = delete;
    PlaybackSendScheduler& operator=(const PlaybackSendScheduler&) = delete;

    /// 【GUI 线程】换血快照（全量替换）。worker 下一拍（≤5ms）采纳：
    /// 撤销旧快照全部 Artnet 状态表桶（新配置下一拍重推——旧 applyPayload
    /// releaseOutputs 同口径）；解码器按绝对路径缓存跨快照复用。传空
    /// shared_ptr = 清空全部序列。
    void installSnapshot(std::shared_ptr<const Snapshot> snap);

    /// 【GUI 线程】seek 通知（视图拖播放头 flush / OSC /currentFrame 命令，
    /// controller seekRequestedUs 装配）：worker 立即唤醒，暂停态对该时刻
    /// 求值一帧（跨帧补发 cap 内——旧 updateControlTriggers 拖动小步补发
    /// 同语义），播放态作下一拍提示。
    void onSeek(std::int64_t us);

    /// 诊断：worker 线程存活旗标（run() 首行置位、任何退出路径复位——
    /// 异常终止时 DMX/OSC 静默停摆的面子问题（审计 CONC-2），排查时先看它）
    bool workerAlive() const {
        return alive_.load(std::memory_order_acquire);
    }

private:
    void run();        // 线程入口：兜底壳（异常永不穿出线程函数）
    void runGuarded(); // 线程主循环（原 run() 体——审计 CONC-1 壳化拆分）

    // ---- worker 私有运行态（仅 run() 线程触碰；快照经 mutex 交接）--------
    struct MappingRun {
        std::int64_t last_frame = -1; ///< 上次已发绝对帧号（usToFrames 域；
                                      ///  -1 = 未初始化只发当前帧；出区间复位）
        /// 【审计 PERF-1b】快照采纳时预编译的求值函数（与快照同生共死：
        /// QJSValue 绑定 worker 私有 QJSEngine，快照换血随 assign 重建，
        /// 严禁跨 engine/跨快照存活）。ok=false（编译失败/字符串直发型）
        /// 运行期走 engine.evaluate 原路径——行为与旧实现逐位一致。
        struct Compiled {
            bool ok = false;
            QJSValue fn; ///< function(){ with(Math) { return (expr); } }
        };
        std::vector<Compiled> compiled; ///< 与 seq.entries 下标对齐
    };

public:
    /// Curve 运行态之单调插值切线表（复刻 CurvesNode/Core/Curve1DCore.cpp 的
    /// MonoCurve：Fritsch–Carlson 限幅 Hermite——y=f(progress) 函数
    /// 语义，严格单调不过冲；xs/ys/ms 三表等长）。改动两侧须同步。
    /// 【2026-12-07 public 化】SendScheduler.cpp 匿名命名空间算法辅助函数
    ///（buildCurveMono/curveMonoEval）签名直接引用本类型——嵌套 private
    /// 拒绝 free 函数签名（C2248）；纯值载体公开不暴露可变运行态。
    struct CurveMono {
        /// 1D 单调插值切线表
        std::vector<double> xs;   ///< 节点 X（升序，=进度 0~1 域）
        std::vector<double> ys;   ///< 节点 Y（输出值）
        std::vector<double> ms;   ///< 节点切线 dy/dx（Fritsch-Carlson 限幅后）
    };

private:
    struct CurveRun {
        std::int64_t last_frame = -1;        ///< 同 MappingRun 去重/复位语义
        std::vector<std::array<float, 3>> sample_pos; ///< 弧长样本位置
        std::vector<double> sample_dist;     ///< 累积弧长（与 sample_pos 等长）
        double arc_length = 0.0;             ///< 总弧长（= sample_dist.back()）
        /// 【审计 PERF-1b】与 MappingRun::Compiled 同构（CurveSeq.entries
        /// 对齐；表达式空=List [x,y,z] 的条目不占编译——ok=false 直通）
        std::vector<MappingRun::Compiled> compiled;
        /// 【三维分化 2026-12-07】dim==1 专用：单调插值切线表（快照采纳期
        /// 一次构建；dim≠1 时空置不用——弧长样本表同样只服务 dim 2/3）
        CurveMono mono;
    };
    /// DMX 视频解码器（ArtnetClipModel 解码栈移植；按绝对路径缓存跨快照
    /// 复用——懒打开/校验/定位解码/提取，全部 worker 线程私有状态）
    struct DmxDecoder {
        AVFormatContext* fmt    = nullptr;
        AVCodecContext*  codec  = nullptr;
        AVFrame*         frame  = nullptr;
        AVPacket*        packet = nullptr;
        QString opened_path;    ///< 已打开绝对路径（复用判定）
        int video_stream = -1;
        double time_base = 0.0;
        double video_fps = 0.0;
        int w = 0, h = 0;       ///< 宽恒 512（DMX 通道数）；高 = universe 数
        std::vector<QByteArray> dmx; ///< 每 universe 512 字节缓存
        /// 【审计 PERF-2】上次成功解出帧的 pts（时间戳域）。前向连续目标
        ///（差 ≤2 帧间隔）免 seek 顺序读；INT64_MIN = 无基线（走 seek）。
        int64_t last_decoded_ts = INT64_MIN;
        bool ensureOpened(const QString& abs_path);  ///< 懒打开 + 校验
        bool readFrameAt(double seconds);            ///< 定位 + 解码一帧
        void extractDmx();                           ///< 当前帧 → dmx
        void reset();                                ///< 释放解码链
        ~DmxDecoder() { reset(); }
    };
    struct ArtnetRun {
        std::shared_ptr<DmxDecoder> dec; ///< 按路径缓存（跨快照复用）
        std::int64_t last_video_frame = -1; ///< 去重键 = 视频自身相对帧号
    };

    std::mutex              mutex_;
    std::condition_variable cv_;
    bool    quit_             = false;  ///< 退出标志
    bool    snapshot_pending_ = false;  ///< 待采纳快照（醒发条件之一）
    std::int64_t seek_us_     = -1;     ///< 待消费 poke（-1 = 无）
    std::shared_ptr<const Snapshot> pending_;   ///< 待采纳快照（锁内交接）
    std::shared_ptr<const Snapshot> current_;   ///< 生效快照（worker 只读）
    // 【审计 CONC-2 锁序存档】clock_ 只读但调用有约束：仅 worker 线程调用
    // （GUI 侧从不触）；锁内锁外皆可——lambda 自身只持 runtime/preview
    // 内部锁，与本 mutex_ 无环（锁内读时钟处注释同源）。
    ClockFn clock_;                     ///< 时钟源（构造注入，只读）
    std::atomic<bool> alive_{false};    ///< worker 存活旗标（run 首行置位/
                                        ///  退出复位；诊断用非同步原语）

    std::thread worker_;    ///< 调度线程（最后声明：构造完毕再启动）
};

} // namespace ms
