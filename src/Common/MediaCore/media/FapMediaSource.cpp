// ============================================================================
//  FapMediaSource 实现 —— 见 FapMediaSource.hpp 与设计文档 §6
// ============================================================================

#include "FapMediaSource.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include "runtime/AssetPath.hpp"   // ms::assetResolvePath（归集寻址统一真相）
#include "fap/FapTypes.h"

// Vidvox HapDecode（hap_codec 静态库；与 FfmpegMediaSource 同库同函数）
#include "hap.h"

namespace ms {

namespace {

/// HapDecode 串行回调（同 FfmpegMediaSource::hapSyncDecodeCallback）
void fapSyncDecodeCallback(HapDecodeWorkFunction fn, void* p,
                            unsigned int count, void* /*info*/) {
    for (unsigned int i = 0; i < count; ++i) fn(p, i);
}

/// HapTextureFormat → GL 常量（hap.h 枚举值即 GL 常量，显式映射防漂移）
std::uint32_t hapTexToGl(unsigned int tex) noexcept {
    switch (tex) {
        case HapTextureFormat_RGB_DXT1:  return 0x83F0u;  // GL_COMPRESSED_RGB_S3TC_DXT1
        case HapTextureFormat_RGBA_DXT5: return 0x83F3u;  // GL_COMPRESSED_RGBA_S3TC_DXT5
        default:                         return 0;
    }
}

/// codec_variant 是否 DXT 直传安全（Hap1=RGB/DXT1、Hap5=RGBA/DXT5；
/// HapQ/HapQ-Alpha 的 DXT5 块承载 YCoCg——直传必花屏，恒走 avcodec 软解）
bool variantDxtSafe(std::uint8_t v) noexcept {
    return v == fap::kVariantHap1 || v == fap::kVariantHap5;
}

/// codec_variant → ffmpeg hap 解码器 codec_tag（hapdec hap_init 的 switch 判据；
/// 不设 tag 落 default 分支 → AVERROR_DECODER_NOT_FOUND。ffmpeg 无 Hap4/HapZ，
/// 双纹理 HapQ-Alpha 用 HapM、alpha-only 用 HapA）
std::uint32_t variantToTag(std::uint8_t v) noexcept {
    switch (v) {
        case fap::kVariantHap1:      return MKTAG('H', 'a', 'p', '1');
        case fap::kVariantHap5:      return MKTAG('H', 'a', 'p', '5');
        case fap::kVariantHapQ:      return MKTAG('H', 'a', 'p', 'Y');
        case fap::kVariantHapQAlpha: return MKTAG('H', 'a', 'p', 'M');
        default:                      return 0;
    }
}

}  // namespace

// 开关：与 FfmpegMediaSource::dxtPassthroughEnabled 同源策略（进程级缓存）
bool FapMediaSource::dxtPassthroughEnabled() {
#ifdef __ANDROID__
    return false;  // GLES 3.1 无 S3TC：直传无收益（与 FfmpegMediaSource 同口径）
#else
    static const bool enabled = [] {
        const char* env = std::getenv("MS_DXT_PASSTHROUGH");
        return !(env != nullptr && std::strcmp(env, "0") == 0);
    }();
    return enabled;
#endif
}

FapMediaSource::FapMediaSource(std::string assets_root, AssetKind kind)
    : assets_root_(std::move(assets_root)), kind_(kind) {}

FapMediaSource::~FapMediaSource() {
    release();
}

void FapMediaSource::release() {
    open_ = false;
    has_frame_ = false;
    cur_index_ = -1;
    clearPublished();

    if (sws_) { sws_freeContext(sws_); sws_ = nullptr; }
    sws_src_fmt_ = -1;
    if (pkt_)   { av_packet_free(&pkt_); }
    if (frame_) { av_frame_free(&frame_); }
    if (codec_) { avcodec_free_context(&codec_); }

    dxt_.clear();
    dxt_max_bytes_ = 0;
    dxt_format_ = 0;
    dxt_stride_ = 0;
    rgba_.clear();
    payload_.clear();
    reader_ = fap::Reader{};
}

bool FapMediaSource::prepare(const Asset& asset) {
    release();  // 幂等重置

    const std::string full = ms::assetResolvePath(assets_root_, asset.path);

    // 存在性预检（与 FfmpegMediaSource 同容错：明确失败原因）
    const std::filesystem::path fsp(
        reinterpret_cast<const char8_t*>(full.c_str()));
    std::error_code ec;
    if (!std::filesystem::exists(fsp, ec) || ec) {
        std::fprintf(stderr, "media: fap asset file not found: %s\n", full.c_str());
        return false;
    }

    // 打开容器：magic/version/索引求和校验在 open 内完成（损坏即早失败）
    if (fap::Reader::open(full, reader_) != fap::Err::Ok) {
        std::fprintf(stderr, "media: fap open/verify failed: %s\n", full.c_str());
        reader_ = fap::Reader{};
        return false;
    }
    open_ = true;

    const fap::Header& h = reader_.header();
    width_  = static_cast<int>(h.width);
    height_ = static_cast<int>(h.height);
    frame_count_ = h.frame_count;
    if (width_ <= 0 || height_ <= 0 || frame_count_ == 0) {
        std::fprintf(stderr, "media: fap invalid header (w=%d h=%d frames=%u): %s\n",
                     width_, height_, frame_count_, full.c_str());
        release();
        return false;
    }

    // 帧率/时长：Header fps 有理数 → span；无效时 duration/frame_count 兜底
    fps_ = (h.fps_num > 0 && h.fps_den > 0)
               ? static_cast<double>(h.fps_num) / static_cast<double>(h.fps_den)
               : 0.0;
    if (fps_ > 0.0) {
        frame_span_us_ = static_cast<std::int64_t>(
            1000000.0 * static_cast<double>(h.fps_den) /
                static_cast<double>(h.fps_num) + 0.5);
        duration_us_ = static_cast<std::int64_t>(
            static_cast<double>(frame_count_) * frame_span_us_);
    } else {
        frame_span_us_ = h.duration_us > 0
                             ? h.duration_us / static_cast<std::int64_t>(frame_count_)
                             : 33'333;
        duration_us_ = h.duration_us;
    }

    // 域分发（源头选域）：直传需同时满足 桌面开关 + DXT 安全变体
    dxt_active_ = variantDxtSafe(h.codec_variant) && dxtPassthroughEnabled();
    if (dxt_active_) {
        // DXT 输出缓冲：恒 max size（16B/块上限，DXT1 实际 8B/块）——
        // HapDecode 按容量写全程在 size() 内（合法）；不再每帧缩放缓冲
        const std::size_t bx = (static_cast<std::size_t>(width_) + 3) / 4;
        const std::size_t by = (static_cast<std::size_t>(height_) + 3) / 4;
        dxt_max_bytes_ = bx * by * 16;
        dxt_.assign(dxt_max_bytes_, 0);
        std::fprintf(stderr,
                     "media: fap decode path: HAP DXT passthrough (%dx%d, %u frames, variant=%u)\n",
                     width_, height_, frame_count_, h.codec_variant);
    } else {
        // avcodec hap 软解（Android / HapQ 系 / 开关关）
        const AVCodec* dec = avcodec_find_decoder(AV_CODEC_ID_HAP);
        if (!dec) {
            std::fprintf(stderr, "media: no hap decoder: %s\n", full.c_str());
            release();
            return false;
        }
        codec_ = avcodec_alloc_context3(dec);
        // 原始 HAP 帧无容器级参数：宽高/tag 须调用方提供——
        //   * 无宽高 → hap_init 的 av_image_check_size 报 EINVAL
        //   * 无 codec_tag → hap_init switch default → AVERROR_DECODER_NOT_FOUND
        if (codec_) {
            codec_->width  = width_;
            codec_->height = height_;
            codec_->codec_tag = variantToTag(h.codec_variant);
        }
        if (!codec_ || codec_->codec_tag == 0 ||
            avcodec_open2(codec_, dec, nullptr) < 0) {
            std::fprintf(stderr, "media: hap decoder init failed: %s\n", full.c_str());
            release();
            return false;
        }
#ifdef __ANDROID__
        codec_->thread_count = 4;  // 容器内存配额（同 FfmpegMediaSource 策略）
#else
        codec_->thread_count = 0;
#endif
        frame_ = av_frame_alloc();
        pkt_   = av_packet_alloc();
        if (!frame_ || !pkt_) {
            release();
            return false;
        }
        rgba_.resize(static_cast<std::size_t>(width_) * height_ * 4);
        stride_ = static_cast<std::size_t>(width_) * 4;
        std::fprintf(stderr,
                     "media: fap decode path: avcodec hap soft decode -> RGBA (%dx%d, %u frames)\n",
                     width_, height_, frame_count_);
    }
    payload_.reserve(1 << 20);
    return true;
}

bool FapMediaSource::produce(std::int64_t media_us) {
    if (!open_ || frame_count_ == 0) return false;

    // 帧号寻址：全 I 帧 + 显式帧率 → 直接命中（越界钳制播尾停留）
    std::int64_t idx = media_us / frame_span_us_;
    if (idx < 0) idx = 0;
    if (idx >= static_cast<std::int64_t>(frame_count_))
        idx = static_cast<std::int64_t>(frame_count_) - 1;

    if (has_frame_ && idx == cur_index_) return true;  // 缓存命中（零解码）
    return decodeAndPublish(static_cast<std::uint32_t>(idx));
}

bool FapMediaSource::decodeAndPublish(std::uint32_t index) {
    std::int64_t pts_us = 0;
    if (reader_.frameAt(index, payload_, pts_us) != fap::Err::Ok) {
        std::fprintf(stderr, "media: fap frame read failed (index=%u)\n", index);
        return false;  // 旧帧保留在发布槽（渲染端按 pts 继续消费）
    }

    const bool ok = dxt_active_ ? publishDxt(payload_, pts_us)
                                : publishRgba(payload_, pts_us);
    if (ok) {
        cur_index_  = static_cast<std::int64_t>(index);
        cur_pts_us_ = pts_us;
        has_frame_  = true;
    }
    return ok;
}

bool FapMediaSource::publishDxt(const std::vector<std::uint8_t>& payload,
                                 std::int64_t pts_us) {
    if (dxt_max_bytes_ == 0 || payload.empty()) return false;
    unsigned long used = 0;
    unsigned int  tex  = 0;
    // 纹理索引恒 0（单纹理 Hap1/Hap5；与 FfmpegMediaSource 同语义）
    const unsigned int rc = HapDecode(payload.data(),
                                      static_cast<unsigned long>(payload.size()),
                                      0, fapSyncDecodeCallback, nullptr,
                                      dxt_.data(),
                                      static_cast<unsigned long>(dxt_max_bytes_),
                                      &used, &tex);
    if (rc != HapResult_No_Error) {
        std::fprintf(stderr, "media: fap HapDecode failed (rc=%u size=%zu)\n",
                     rc, payload.size());
        return false;
    }
    dxt_format_ = hapTexToGl(tex);
    if (dxt_format_ == 0) return false;
    const std::size_t bytes_per_block =
        (tex == HapTextureFormat_RGB_DXT1) ? 8 : 16;
    dxt_stride_ = static_cast<std::uint32_t>(
        ((static_cast<std::size_t>(width_) + 3) / 4) * bytes_per_block);
    // 【2026-12-03 修复 UB】原 dxt_.resize(used) 把工作缓冲缩到本帧实际
    // 大小，下一帧 HapDecode 仍按 dxt_max_bytes_ 容量写——写越 size() 区
    // 严格 UB（capacity 内侥幸可用）。现在 dxt_ 恒 max size（prepare 定，
    // 不再缩），HapDecode 写入全程合法；发布拷贝一次性精确拷贝。

    auto pf = std::make_shared<PublishedFrame>();
    pf->domain     = FrameDomain::CpuDxt;
    pf->dxt.assign(dxt_.data(), dxt_.data() + used);  // 精确长度拷贝
    pf->width      = width_;
    pf->height     = height_;
    pf->stride     = dxt_stride_;
    pf->dxt_format = dxt_format_;
    pf->pts_us     = pts_us;
    publish(std::move(pf));
    return true;
}

bool FapMediaSource::publishRgba(const std::vector<std::uint8_t>& payload,
                                  std::int64_t pts_us) {
    if (!codec_ || !pkt_ || !frame_ || payload.empty()) return false;

    // 帧比特流 → AVPacket（拷贝进带 padding 的包缓冲；HAP 全 I 帧 1 包 1 帧）
    if (av_new_packet(pkt_, static_cast<int>(payload.size())) < 0) return false;
    std::memcpy(pkt_->data, payload.data(), payload.size());
    pkt_->pts = static_cast<std::int64_t>(cur_index_ + 1);  // 帧序占位（日志/调试）
    pkt_->dts = pkt_->pts;

    if (avcodec_send_packet(codec_, pkt_) < 0) {
        av_packet_unref(pkt_);
        return false;
    }
    av_packet_unref(pkt_);

    if (avcodec_receive_frame(codec_, frame_) < 0) return false;

    // 源格式 → RGBA（sws 上下文按源格式缓存重建）
    if (sws_src_fmt_ != static_cast<int>(frame_->format) || !sws_) {
        if (sws_) sws_freeContext(sws_);
        sws_ = sws_getContext(frame_->width, frame_->height,
                              static_cast<AVPixelFormat>(frame_->format),
                              width_, height_, AV_PIX_FMT_RGBA,
                              SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws_) {
            sws_src_fmt_ = -1;
            av_frame_unref(frame_);
            return false;
        }
        sws_src_fmt_ = static_cast<int>(frame_->format);
    }
    std::uint8_t* dst[4]    = { rgba_.data(), nullptr, nullptr, nullptr };
    int           dst_linesize[4] = { static_cast<int>(stride_), 0, 0, 0 };
    sws_scale(sws_, frame_->data, frame_->linesize, 0, frame_->height,
              dst, dst_linesize);
    av_frame_unref(frame_);

    auto pf = std::make_shared<PublishedFrame>();
    pf->domain = FrameDomain::CpuRgba;
    pf->rgba   = rgba_;  // 拷贝语义（保持"源侧数据保留"一致性）
    pf->width  = width_;
    pf->height = height_;
    pf->stride = static_cast<std::uint32_t>(stride_);
    pf->pts_us = pts_us;
    publish(std::move(pf));
    return true;
}

void FapMediaSource::publish(std::shared_ptr<const PublishedFrame> pf) {
    published_.store(std::move(pf), std::memory_order_release);
}

void FapMediaSource::clearPublished() {
    published_.store(nullptr, std::memory_order_release);
}

bool FapMediaSource::frameView(FrameView& out) const {
    const auto pf = published_.load(std::memory_order_acquire);
    if (!pf) return false;
    out.width  = pf->width;
    out.height = pf->height;
    out.stride = pf->stride;
    out.domain = pf->domain;
    out.pts_us = pf->pts_us;
    out.keep   = pf;  // 保活：draw 期间快照引用计数 ≥ 1
    if (pf->domain == FrameDomain::CpuDxt) {
        if (pf->dxt.empty()) return false;
        out.dxt        = pf->dxt.data();
        out.dxt_format = pf->dxt_format;
        out.rgba       = nullptr;
        out.native     = nullptr;
    } else {
        if (pf->rgba.empty()) return false;
        out.rgba   = pf->rgba.data();
        out.dxt    = nullptr;
        out.native = nullptr;
    }
    return true;
}

// 帧号寻址选帧：单槽 + 半帧容差未来帧拒绝（与 FfmpegMediaSource 同口径）。
// 同步解码语义下 produce(目标) 已发布目标帧（pts ≤ target 恒成立）；
// 拒绝只发生在跳回过渡期（渲染目标先于解码目标到达）——占位跳过，
// 等 produce 发布目标帧（不画错时刻内容）。
bool FapMediaSource::frameViewAt(std::int64_t target_us, FrameView& out) const {
    const auto pf = published_.load(std::memory_order_acquire);
    if (!pf) return false;
    const std::int64_t tol = frame_span_us_ / 2;
    if (pf->pts_us > target_us + tol) return false;  // 未来帧拒绝
    return frameView(out);
}

}  // namespace ms
