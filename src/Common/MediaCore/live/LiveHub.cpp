// ============================================================================
//  LiveHub 实现 —— 注册表 + 组播转发（Feed → MpegTsSender）
//  （2026-11-21 NDI 分发退役：原 NDIlib_send 再发布整段删除，组播为
//   唯一分发通道；NDI 仅存于采集段 NdiIngest——editor 收外部源）
// ============================================================================

#include "live/LiveHub.hpp"

#include <cstdio>

extern "C" {
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include "live/LiveFramePool.hpp" // 输出帧池（WorkScaler 缩放帧分配）
#include "live/MpegTsSender.hpp" // 组播发送器完整定义（Entry 析构需要）

namespace ms {

// ---------------------------------------------------------------------------
// WorkScaler —— publish 前统一缩放到链路工作分辨率（2026-12-07 用户定案
// 「以效果尺寸为准，素材缩放到效果尺寸」）
//
// 线程模型：目标尺寸 = 原子量（ensureAsset/调度线程写，回调线程读）；
// sws 上下文仅回调线程触碰（每素材一条 ingest 线程——无并发）。源尺寸
// 变化才重建 sws（窗口拖拽期源端每帧变尺寸也只重建微秒级 sws，不触发
// 下游编码会话/display 纹理——本特性的存在意义）。
// ---------------------------------------------------------------------------
struct WorkScaler {
    std::atomic<std::int32_t> dst_w{0}; ///< 目标宽（<=0 = 直通）
    std::atomic<std::int32_t> dst_h{0}; ///< 目标高

    LiveFramePool::Ptr       pool = LiveFramePool::create(4); ///< 输出帧池
    SwsContext*              sws = nullptr;                    ///< 缓存上下文
    int                      sws_src_w = 0, sws_src_h = 0;
    int                      sws_dst_w = 0, sws_dst_h = 0;

    ~WorkScaler() {
        if (sws) sws_freeContext(sws);
    }

    /// ingest 回调入口：返回可能被替换的新帧（目标 <=0 / 尺寸已符 /
    /// sws 建失败 = 原帧直通，永不丢帧）
    LiveFramePtr process(LiveFramePtr frame) {
        if (!frame) return frame;
        const std::int32_t dw = dst_w.load(std::memory_order_relaxed);
        const std::int32_t dh = dst_h.load(std::memory_order_relaxed);
        if (dw <= 0 || dh <= 0) return frame; // 直通（旧文件/未解算）
        if (frame->w == dw && frame->h == dh) return frame;

        if (sws == nullptr || sws_src_w != frame->w || sws_src_h != frame->h ||
            sws_dst_w != dw || sws_dst_h != dh) {
            SwsContext* ctx = sws_getContext(
                frame->w, frame->h, AV_PIX_FMT_RGBA, dw, dh, AV_PIX_FMT_RGBA,
                SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (ctx == nullptr) return frame; // 建失败 → 直通兜底
            if (sws) sws_freeContext(sws);
            sws       = ctx;
            sws_src_w = frame->w;
            sws_src_h = frame->h;
            sws_dst_w = dw;
            sws_dst_h = dh;
        }

        auto out  = pool->acquire();
        out->w    = dw;
        out->h    = dh;
        out->pts_us = frame->pts_us;
        out->rgba.resize(static_cast<std::size_t>(dw) * dh * 4);
        const uint8_t* src[4]  = {frame->rgba.data(), nullptr, nullptr, nullptr};
        int            sstr[4] = {frame->w * 4, 0, 0, 0};
        uint8_t*       dst[4]  = {out->rgba.data(), nullptr, nullptr, nullptr};
        int            dstr[4] = {dw * 4, 0, 0, 0};
        if (sws_scale(sws, src, sstr, 0, frame->h, dst, dstr) != dh)
            return frame; // 缩放异常 → 原帧直通（不丢帧，宁大勿黑）
        return out;
    }
};

// ---------------------------------------------------------------------------
// 单例与静态探针
// ---------------------------------------------------------------------------
LiveHub& LiveHub::instance() {
    static LiveHub hub;
    return hub;
}

// ---------------------------------------------------------------------------
// 析构：统一回收全部条目（Ingest/组播线程 join）。
// 【修复 2026-11-10】此前无析构——用过 Live 素材的进程退出时，静态单例
// 隐式析构 entries_，携带 joinable 线程的 Entry 随 map 析构 =
// std::thread 析构 joinable 线程 → std::terminate()（退出必崩）。
// 正常路径 editor main 已显式 clear()；本析构为兑底网（空表零成本）。
// ---------------------------------------------------------------------------
LiveHub::~LiveHub() { clear(); }

std::shared_ptr<LiveHub::Feed> LiveHub::probeFeed(const std::string& asset_id) {
    auto& hub = instance();
    std::lock_guard<std::mutex> lock(hub.mutex_);
    const auto it = hub.entries_.find(asset_id);
    return it == hub.entries_.end() ? nullptr : it->second->feed;
}

// ---------------------------------------------------------------------------
// ensureAsset：Ingest + Feed + 组播 sender（幂等）
// ---------------------------------------------------------------------------
void LiveHub::ensureAsset(const Asset& asset) {
    if (asset.kind != AssetKind::Live) return;

    std::lock_guard<std::mutex> lock(mutex_);
    auto& entry = entries_[asset.id];
    if (entry == nullptr) entry = std::make_unique<Entry>();

    // ---- Feed：预览出口（探针句柄；每素材唯一）----
    if (entry->feed == nullptr) entry->feed = std::make_shared<Feed>();

    // ---- 工作分辨率目标（2026-12-07）：每次 ensure 都刷新原子量——
    // 窗口缩放/取景改动的下发随到随生效（回调逐帧自适应，零重建）。
    // 0 = 直通（素材未上时间轴/旧文件）。
    if (entry->scaler == nullptr)
        entry->scaler = std::make_shared<WorkScaler>();
    entry->scaler->dst_w.store(asset.live_work_w, std::memory_order_relaxed);
    entry->scaler->dst_h.store(asset.live_work_h, std::memory_order_relaxed);

    // ---- 启用闸（2026-11-23 用户定案「启用才捕获下发」）-----------------
    // 未启用 = 停止采集 + 停止组播下发（收端/发送器拆净，Entry/Feed 保留
    // 占位——再次启用时下方装配路径按指纹重建）。这是捕获与下发的唯一
    // 运行开关：编辑端 Live 片段「启用/停止」按钮 → asset.live_enabled
    // 随场景 pb 分发，display 端启停与编辑端同源。
    if (!asset.live_enabled) {
        if (entry->ingest != nullptr || entry->mcast != nullptr) {
            std::fprintf(stderr, "live-hub: %s: not enabled, stopping ingest and multicast dispatch\n",
                         asset.id.c_str());
            std::fflush(stderr);
        }
        if (entry->ingest) {
            entry->ingest->stop();
            entry->ingest.reset();
        }
        entry->ingest_source.clear(); // 装配指纹一并清零——重新启用时
        entry->ingest_latency = -1;   // 即使源未变也走重建（幂等保证）
        entry->ingest_kind    = -1;
        stopEntry(*entry); // 停组播线程（调用方持 mutex_，join 后回调绝迹）
        return;
    }

    // ---- Ingest：收外部源 → Feed（注册表分派；未实现类型仅占位）----
    // 【2026-11-10 源切换修复】ingest 装配指纹（源名/延迟/类型）变化 →
    // 停旧建新——旧版只在 ingest 为空时创建，用户在编辑端切换源后 Hub
    // 永远转发旧源画面（Feed 句柄保留：预览端不断流，仅收源短暂换轨）。
    // stop 在持锁下 join（≤500ms 一次性，切换为低频点击操作；Feed 自带
    // mutex_，预览取帧不经本锁）。
    if (entry->ingest != nullptr &&
        (entry->ingest_source != asset.live_source_name ||
         entry->ingest_latency != asset.live_latency ||
         entry->ingest_kind != asset.live_ingest)) {
        std::fprintf(stderr, "live-hub: %s: source changed ('%s' -> '%s'), rebuilding receiver\n",
                     asset.id.c_str(), entry->ingest_source.c_str(),
                     asset.live_source_name.c_str());
        std::fflush(stderr);
        entry->ingest->stop();
        entry->ingest.reset();
        entry->ingest_source.clear();
        entry->ingest_latency = -1;
        entry->ingest_kind    = -1;
    }
    if (entry->ingest == nullptr) {
        const IngestDesc* desc = findIngest(asset.live_ingest);
        if (desc == nullptr || !desc->implemented ||
            asset.live_source_name.empty()) {
            std::fprintf(stderr,
                         "live-hub: %s: ingest=%d unsupported or empty source name, skip "
                         "Ingest (feed placeholder only)\n",
                         asset.id.c_str(), asset.live_ingest);
            std::fflush(stderr);
        } else {
            std::weak_ptr<Feed> weak_feed = entry->feed; // 悬垂安全：Hub 先于
            // 回调销毁时（clear 持锁 stopEntry join 线程，回调不会越过 Feed
            // 析构——weak 捕获双保险）
            entry->ingest = desc->create(
                asset.live_source_name, asset.live_latency,
                // 延迟预算随捕获端打戳进 pts（应显时刻 = 捕获 + 预算，
                // 2026-11-25 用户定案——预览 Hub 模式排程按帧自带 pts 到
                // 点回放；组播转发由 MpegTsSender 锚 TS PTS 下发）
                asset.live_target_latency_us > 0 ? asset.live_target_latency_us
                                                 : 120'000,
                [weak_feed,
                 weak_scaler = std::weak_ptr<WorkScaler>(entry->scaler)](
                    LiveFramePtr frame) {
                    // 工作分辨率缩放（2026-12-07）：目标 >0 且尺寸不符时
                    // 换缩放帧——预览与组播同源同尺寸（链路恒定，编码
                    // 会话不再因源尺寸变化重建）。scaler 消亡 = 直通。
                    if (auto sc = weak_scaler.lock())
                        frame = sc->process(std::move(frame));
                    if (auto feed = weak_feed.lock())
                        feed->publish(std::move(frame));
                });
            // 【2026-12-07 修复"停止后无法再启用"】start 失败 → 实例整体
            // 丢弃 + 指纹不记——旧版实例残留且指纹照记，后续 ensureAsset
            // 恒命中"已装配"分支永不重建 = 采集永久瘫痪（NDI 运行时初始
            // 化失败/线程创建失败后，再点启用毫无反应的根因）。丢弃后下
            // 次下发重试装配（重试语义与源离线占位一致）。
            if (!entry->ingest->start()) {
                entry->ingest.reset();
                std::fprintf(stderr,
                             "live-hub: %s: receiver start failed, dropped for retry\n",
                             asset.id.c_str());
                std::fflush(stderr);
            } else {
                // 记录装配指纹（下次 ensureAsset 变化检测）——仅成功时
                entry->ingest_source  = asset.live_source_name;
                entry->ingest_latency = asset.live_latency;
                entry->ingest_kind    = asset.live_ingest;
            }
        }
    }

    // ---- 组播 sender（2026-11-21 组播转发；NDI 分发已退役——组播为
    // 唯一分发通道）：live_url 非空 = 启用。URL 或发送网卡变化 → 停旧建新
    //（bind_ip 纳入指纹——原仅比 URL，属性面板改「发送网卡」不生效）。
    if (entry->mcast_url != asset.live_url ||
        entry->mcast_bind_ip != asset.live_bind_ip) {
        if (entry->mcast != nullptr) {
            entry->mcast->stop();
            entry->mcast.reset();
            entry->mcast_url.clear();
            entry->mcast_bind_ip.clear();
        }
        if (!asset.live_url.empty()) {
            entry->mcast = std::make_unique<MpegTsSender>(
                asset.live_url, entry->feed, asset.live_bind_ip);
            if (entry->mcast->start()) {
                entry->mcast_url     = asset.live_url;
                entry->mcast_bind_ip = asset.live_bind_ip;
                // 编码器名不在此打（惰性装配——首帧后才有值，此处恒空）
                std::fprintf(stderr, "live-hub: %s: multicast forwarding '%s'\n",
                             asset.id.c_str(), asset.live_url.c_str());
            } else {
                entry->mcast.reset(); // 线程创建失败：下次 ensure 重试
                std::fprintf(stderr, "live-hub: %s: multicast forward start failed (%s)\n",
                             asset.id.c_str(), asset.live_url.c_str());
            }
            std::fflush(stderr);
        }
    }
}

// ---------------------------------------------------------------------------
// stopEntry：停组播线程（调用方持 mutex_）
// ---------------------------------------------------------------------------
void LiveHub::stopEntry(Entry& entry) {
    if (entry.mcast != nullptr) {
        entry.mcast->stop();
        entry.mcast.reset();
        entry.mcast_url.clear();
        entry.mcast_bind_ip.clear();
    }
}

// ---------------------------------------------------------------------------
// dropAsset / clear
// ---------------------------------------------------------------------------
void LiveHub::dropAsset(const std::string& asset_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(asset_id);
    if (it == entries_.end()) return;
    stopEntry(*it->second); // 停组播线程（join 后回调链不再触发）
    if (it->second->ingest) it->second->ingest->stop();
    entries_.erase(it);
}

void LiveHub::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [id, entry] : entries_) {
        stopEntry(*entry);
        if (entry->ingest) entry->ingest->stop();
    }
    entries_.clear();
}

} // namespace ms
