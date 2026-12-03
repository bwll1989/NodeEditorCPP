// ============================================================================
//  FapMediaSource.hpp —— .fap 专用格式视频源（IMediaSource 实现，S3）
//
//  契约：docs/fap容器库详细设计_2026-11-30.md §6
//  数据面：fap::Reader 读帧比特流（XOR 已还原，与 FFmpeg hap 编码器 packet
//  逐字节同构）→ 与 FfmpegMediaSource 完全相同的 HapDecode 旁路 →
//  PublishedFrame 发布槽 → 渲染端零改动（CpuDxt 域消费已存在）。
//
//  域分发（源头选域，GlRenderer 零改动）：
//    * 桌面 + Hap1/Hap5 + 直传开关开 → HapDecode 旁路 → CpuDxt（GL 直传）；
//    * 安卓 / HapQ 系（YCoCg，直传会花屏）/ 开关关 → avcodec hap 解码 +
//      swscale → CpuRgba（FFmpeg hap 解码器原生支持全部变体）。
//
//  produce 时间语义（比 FfmpegMediaSource 简单一档）：
//  .fap 全 I 帧 + 显式帧率 + 帧级随机寻址（frameAt）——帧号 = media_us /
//  frame_span 直接命中，无 GOP/关键帧/seek 复杂度；单槽发布 + 未来帧拒绝
//  （frameViewAt 半帧容差同口径）。
//
//  线程约束与 FfmpegMediaSource 相同：prepare/produce/release 单线程串行，
//  frameView/frameViewAt 渲染线程任意时刻（原子发布槽）。
// ============================================================================

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "engine/MediaFactory.hpp"   // IMediaSource/FrameView/FrameDomain/Asset
#include "media/FfmpegMediaSource.hpp"  // PublishedFrame（发布快照类型复用）
#include "fap/FapReader.hpp"

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace ms {

/// Asset 是否 .fap 专用格式视频（creator 分流判据：扩展名大小写不敏感）。
/// 两处注册点（RenderThread / PreviewSourceAssembly）共用同一真相。
inline bool isFapAsset(const Asset& a) noexcept {
    const std::string& p = a.path;
    if (p.size() < 4) return false;
    static constexpr char kExt[4] = {'.', 'f', 'a', 'p'};
    const char* t = p.c_str() + (p.size() - 4);
    for (int i = 0; i < 4; ++i) {
        char c = t[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != kExt[i]) return false;
    }
    return true;
}

class FapMediaSource final : public IMediaSource {
public:
    /// \param assets_root 素材根目录（UTF-8，可空；语义同 FfmpegMediaSource）
    /// \param kind 工厂注册键（恒 AssetKind::Video——.fap 由 creator 内按
    ///        扩展名分流创建）
    explicit FapMediaSource(std::string assets_root = "",
                             AssetKind kind = AssetKind::Video);
    ~FapMediaSource() override;

    // ---- IMediaSource 接口 -------------------------------------------------
    AssetKind kind() const noexcept override { return kind_; }
    bool prepare(const Asset& asset) override;
    bool produce(std::int64_t media_us) override;
    bool frameView(FrameView& out) const override;
    bool frameViewAt(std::int64_t target_us, FrameView& out) const override;
    void release() override;

    // ---- 诊断 ---------------------------------------------------------------
    // 【2026-12-03 清理】原 width/height/duration_us/fps/dxt_active 探测
    // getter 已删：唯一消费方 SceneAssembler::probeFile 改用
    // fap::Reader::probe 直读头（零解码链开销），运行期经 IMediaSource
    // 接口消费，类外无需读内部状态。

    /// DXT 直传开关（与 FfmpegMediaSource::dxtPassthroughEnabled 同源策略：
    /// MS_DXT_PASSTHROUGH=0 关闭；Android 恒关）。独立实现避免为读一个
    /// 开关把 FfmpegMediaSource 头私有段变更扩散到全链重编。
    static bool dxtPassthroughEnabled();

private:
    /// 解码第 index 帧并发布（域分发）；同步更新游标与 has_frame_
    bool decodeAndPublish(std::uint32_t index);

    /// DXT 直传解码当前 payload（HapDecode 旁路）→ 发布 CpuDxt
    bool publishDxt(const std::vector<std::uint8_t>& payload, std::int64_t pts_us);

    /// avcodec hap 软解 payload → swscale → RGBA → 发布 CpuRgba
    bool publishRgba(const std::vector<std::uint8_t>& payload, std::int64_t pts_us);

    /// 统一发布（单槽 + 镜像；发布快照类型复用 PublishedFrame）
    void publish(std::shared_ptr<const PublishedFrame> pf);
    void clearPublished();

    // ---- 装配 ----
    std::string assets_root_;
    AssetKind   kind_;

    // ---- 容器（fap::Reader 句柄语义：ifstream 可移动）----
    fap::Reader reader_;
    bool open_ = false;

    // ---- 流元数据（prepare 填充）----
    int  width_  = 0;
    int  height_ = 0;
    std::uint32_t frame_count_ = 0;
    std::int64_t  frame_span_us_ = 33'333;  ///< 单帧显示时长（us）
    std::int64_t  duration_us_ = 0;
    double        fps_ = 0.0;

    // ---- 解码路径状态 ----
    bool dxt_active_ = false;               ///< HapDecode 旁路生效（prepare 定）
    std::vector<std::uint8_t> dxt_;         ///< DXT 工作缓冲（复用）
    std::uint32_t dxt_format_ = 0;          ///< GL 常量 0x83F0/0x83F3
    std::uint32_t dxt_stride_ = 0;          ///< 压缩块行距
    std::size_t   dxt_max_bytes_ = 0;       ///< 缓冲容量

    AVCodecContext* codec_ = nullptr;       ///< avcodec hap 软解上下文（非直传路径）
    AVFrame*  frame_  = nullptr;            ///< 解码输出帧（复用）
    AVPacket* pkt_    = nullptr;            ///< 输入包装（复用）
    SwsContext* sws_  = nullptr;            ///< 源格式 → RGBA 转换器
    int sws_src_fmt_ = -1;                  ///< 转换器当前源格式
    std::vector<std::uint8_t> rgba_;        ///< RGBA 工作缓冲
    std::size_t stride_ = 0;                ///< RGBA 行字节数

    // ---- 播放游标 ----
    std::int64_t cur_index_ = -1;           ///< 当前已解码帧号（-1 = 无）
    std::int64_t cur_pts_us_ = 0;           ///< 当前帧 pts（素材内部时间）
    bool has_frame_ = false;
    std::vector<std::uint8_t> payload_;     ///< 帧比特流读取缓冲（复用）

    // ---- 发布槽（单槽 atomic shared_ptr；Android 退化互斥槽，同 FfmpegMediaSource）----
#ifdef __ANDROID__
    class AtomicSharedSlotPub {
    public:
        void store(std::shared_ptr<const PublishedFrame> v,
                   std::memory_order = std::memory_order_release) {
            std::lock_guard<std::mutex> lk(m_);
            v_ = std::move(v);
        }
        std::shared_ptr<const PublishedFrame> load(
            std::memory_order = std::memory_order_acquire) const {
            std::lock_guard<std::mutex> lk(m_);
            return v_;
        }
    private:
        mutable std::mutex m_;
        std::shared_ptr<const PublishedFrame> v_;
    };
    using PublishSlot = AtomicSharedSlotPub;
#else
    using PublishSlot = std::atomic<std::shared_ptr<const PublishedFrame>>;
#endif
    PublishSlot published_;
};

}  // namespace ms
