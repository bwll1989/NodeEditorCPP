// ============================================================================
//  IngestBase —— 四个采集器实现（Ndi/Spout/Wgc/Camera）的公共骨架
//  （2026-11-09 复用整理：四份逐行同构的生命周期样板收敛一处）
//
//  收敛的样板（原四份 ×~80 行逐行同构——Ndi/Spout/Wgc/Camera 链式复制）：
//    * start() 幂等 + 线程创建（先置 running 再起线程；创建失败回滚）；
//    * stop() join + connected 复位（幂等）；
//    * 接收线程异常兜底壳（任何漏接异常不得击穿 std::thread →
//      terminate → abort → 进程退出码 3；NDI 原版缺壳——本次统一补齐）；
//    * 诊断三原子（connected / frames_received / frames_dropped）；
//    * 限频日志（[logTag] 前缀）。
//
//  子类只实现：
//    * recvLoop()   —— 接收主体（发现/连接/拉帧循环，自愈语义自持）；
//    * logTag()     —— 日志前缀；
//    * onStart()    —— 启动前置（NDI 运行时 acquire / WGC IsSupported）；
//    * onCleanup()  —— stop 尾部资源销毁（join 后调用；必须幂等）。
//
//  帧出口契约：sink_ 在接收线程执行（订阅方自行保证发布安全）；
//  presentFrame 统一"上抛 + 收帧计数"。
// ============================================================================

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>

#include "live/JitterBuffer.hpp"
#include "live/LiveFramePool.hpp"
#include "live/LiveIngest.hpp"

namespace ms {

class IngestBase : public ILiveIngest {
public:
    bool start() override final;
    void stop()  override final;

    bool          connected()      const noexcept final;
    std::uint64_t framesReceived() const noexcept final;
    std::uint64_t framesDropped()  const noexcept final;

protected:
    IngestBase(std::string source_ref, int latency_mode,
               std::int64_t schedule_delay_us, FrameSink sink);
    ~IngestBase() override; // 未 stop 的实例兜底停线程（RAII）

    IngestBase(const IngestBase&)            = delete;
    IngestBase& operator=(const IngestBase&) = delete;

    // ---- 子类钩子 ----
    /// 接收主体（在异常兜底壳内执行；循环以 running() 为退出条件）
    virtual void recvLoop() = 0;
    /// start 前置（运行时初始化/系统能力检查；false = 拒绝启动）——默认恒真
    virtual bool onStart() { return true; }
    /// stop 尾部资源销毁（join 后调用；必须幂等——NDI recv/finder 销毁等）。
    /// 注意：start 失败（线程创建失败）也会调用——子类按幂等释放
    virtual void onCleanup() {}
    /// 日志前缀（"ndi"/"spout"/"wgc"/"camera"）
    virtual const char* logTag() const noexcept = 0;

    // ---- 子类工具 ----
    /// 限频日志（接收线程专用；输出 "<tag>: <msg>"）
    void logThrottled(const std::string& msg, std::int64_t& last_ms,
                      std::int64_t gap_ms) const noexcept;
    /// 池化新帧（2026-11-23）：子类逐帧构造统一入口——rgba 缓冲跨帧复用
    /// （消每帧 8MB 堆分配 + first-touch 缺页；同分辨率恒零 realloc）。
    /// 填完字段后经 presentFrame 发布（转不可变快照；引用归零自动回池）
    std::shared_ptr<LiveFrame> newFrame() { return pool_->acquire(); }
    /// 帧出口（2026-12-05 抖动治理改道）：收帧计数 + ring 入队/直发。
    /// ring 启用时帧在此蓄水、按 "now ≥ pts−lead" 经 pump 放行——
    /// 收帧计数在入口做，语义 = 到达而非放行（与 start() 注释一致）
    void presentFrame(LiveFramePtr f);
    /// ring 到期帧放行（recvLoop 每拍调用——空闲拍也要调，否则源停帧
    /// 恢复前的到期帧无人放行；未启用 ring 时零开销空操作）
    void pumpPending();
    /// 帧丢弃计数
    void countDropped() noexcept { frames_dropped_.fetch_add(1, std::memory_order_relaxed); }

    // ---- 配置（start 期固定；线程只读）----
    const std::string source_ref_; ///< 连接串（NDI 源名 / sender 名 / SymbolicLink / ref）
    const int         latency_mode_; ///< 0=最低 1=同步（语义按通道解释）
    /// 应显时刻偏移（延迟预算）：本地打戳 = 采集时刻 + 该值（pts 语义 =
    /// 应显时刻，2026-11-25 用户定案——延迟预算在捕获端统一加入）；透传
    /// 上游戳的路径（NdiIngest tc 锚）不适用（上游已含）
    const std::int64_t schedule_delay_us_;
    FrameSink         sink_;       ///< 帧出口（接收线程调用）

    // ---- 抖动缓冲（2026-12-05 camera 卡顿治理；全源共用一条代码路径，
    //      差异只是深度参数——用户定案。子类构造期设定，start() 期建 ring）----
    /// 蓄水深度：0 = 直通（Spout/WGC/Camera/Network 首期恒 0 = 零行为
    /// 变化）；>0 时打戳端已把它折进 pts（应显时刻 = 媒体时刻 + depth）
    std::int64_t jitter_depth_us_ = 0;
    /// 释放提前量（now ≥ pts − lead 放行；须覆盖下游编码+组播+解码预算）
    std::int64_t jitter_lead_us_  = kDefaultJitterLeadUs;
    /// 释放门（非空 = 启用；push/pump 仅接收线程——单线程无锁）
    std::unique_ptr<JitterBuffer> ring_;

    // ---- 运行态（子类循环以 running() 为退出条件）----
    std::thread       worker_;
    std::atomic<bool> running_{false};

    /// 逐帧缓冲池（deleter 归还复用——LiveFramePool.hpp 机制说明；
    /// shared_ptr 持有：帧活得比 Ingest 久时归池回调依然安全。protected
    /// ——自由函数辅助如 CameraIngest::frameFromSample 需经子类转传）
    LiveFramePool::Ptr pool_ = LiveFramePool::create();

    // ---- 诊断（子类可直接置位）----
    std::atomic<bool>          connected_{false};
    std::atomic<std::uint64_t> frames_received_{0};
    std::atomic<std::uint64_t> frames_dropped_{0};

private:
    /// 线程入口 = 异常兜底壳（recvLoop 漏接异常不得击穿 std::thread）
    void recvLoopShell();
};

#ifdef _WIN32
/// wide → UTF-8（Ingest 枚举/连接共用；合并自 WgcIngest/CameraIngest 的
/// 重复匿名副本。wchar_t 是 C++ 核心类型——头文件不引 windows.h）。
/// Win32 专属（WGC/Camera 的宽字符 API；NDI/Network 全平台 UTF-8 直用）
std::string utf8Of(const wchar_t* w);

/// UTF-8 → wide（同上；实现文件含 windows.h，头保持平台中立）
std::wstring wideOf(const std::string& u8);
#endif // _WIN32

} // namespace ms
