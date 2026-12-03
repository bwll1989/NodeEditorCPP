// ============================================================================
//  FapRemux 实现 —— libavformat 读 HAP MOV → FapWriter 包级搬运
//  见 FapRemux.hpp 与设计文档 §5（帧数据零转换）
// ============================================================================

#include "FapRemux.hpp"

#include <random>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/codec_id.h>
#include <libavutil/rational.h>
#include <libavutil/time.h>
}

#include "FapWriter.hpp"

namespace fap {

namespace {

/// MOV codec_tag fourcc → fap codec_variant；不识别返回 0
std::uint8_t tagToVariant(std::uint32_t tag) noexcept {
    char c[5] = {0};
    c[0] = static_cast<char>(tag & 0xFF);
    c[1] = static_cast<char>((tag >> 8) & 0xFF);
    c[2] = static_cast<char>((tag >> 16) & 0xFF);
    c[3] = static_cast<char>((tag >> 24) & 0xFF);
    auto is = [&](const char* t) noexcept {
        return c[0] == t[0] && c[1] == t[1] && c[2] == t[2] && c[3] == t[3];
    };
    if (is("Hap1")) return kVariantHap1;
    if (is("Hap5")) return kVariantHap5;
    if (is("HapY") || is("HapM")) return kVariantHapQ;
    if (is("Hap4") || is("HapZ")) return kVariantHapQAlpha;
    return 0;
}

/// packet pts（回退 dts）→ 微秒；无法确定返回 -1
std::int64_t pktPtsUs(const AVPacket& pkt, const AVStream* st) noexcept {
    std::int64_t t = pkt.pts;
    if (t == AV_NOPTS_VALUE) t = pkt.dts;
    if (t == AV_NOPTS_VALUE || !st) return -1;
    AVRational us{1, 1000000};
    return av_rescale_q(t, st->time_base, us);
}

}  // namespace

RemuxResult remuxMovToFap(const std::string& utf8_mov, const std::string& utf8_fap) {
    RemuxResult result;

    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, utf8_mov.c_str(), nullptr, nullptr) < 0) {
        result.err = Err::Io;
        result.message = "avformat_open_input 失败: " + utf8_mov;
        return result;
    }
    // RAII 兜底：任何提前返回都关闭输入
    struct FmtGuard {
        AVFormatContext* f;
        ~FmtGuard() { if (f) avformat_close_input(&f); }
    } fmtGuard{fmt};

    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        result.err = Err::Io;
        result.message = "avformat_find_stream_info 失败";
        return result;
    }

    const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi < 0) {
        result.err = Err::BadFrame;
        result.message = "输入无视频流";
        return result;
    }
    AVStream* vs = fmt->streams[vi];
    const AVCodecParameters* vpar = vs->codecpar;

    // 守卫：视频必须为 HAP（帧比特流才能原样进 .fap 并被 HapDecode 旁路消费）
    if (vpar->codec_id != AV_CODEC_ID_HAP) {
        result.err = Err::BadFrame;
        result.message = "视频流不是 HAP 编码（codec_id=" +
                         std::to_string(static_cast<int>(vpar->codec_id)) +
                         "），须先经 ffmpeg 转 HAP";
        return result;
    }
    const std::uint8_t variant = tagToVariant(vpar->codec_tag);
    if (variant == 0) {
        result.err = Err::BadFrame;
        result.message = "无法识别的 HAP codec_tag";
        return result;
    }

    // 音轨：AAC → copy；其它 → 丢弃（正常导入链产物恒 AAC）
    int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vi, nullptr, 0);
    AVStream* as = ai >= 0 ? fmt->streams[ai] : nullptr;
    const AVCodecParameters* apar = as ? as->codecpar : nullptr;
    bool audioAac = apar && apar->codec_id == AV_CODEC_ID_AAC;
    if (as && !audioAac) {
        result.message = "音轨非 AAC（codec_id=" +
                         std::to_string(static_cast<int>(apar->codec_id)) + "），已丢弃音轨";
        as = nullptr;
        ai = -1;
    }

    // 头部元数据：宽高（DXT 块对齐应由上游 ffmpeg -vf 保证）、帧率、CSPRNG 种子
    Header hdr;
    hdr.codec_variant = variant;
    hdr.width  = static_cast<std::uint32_t>(vpar->width);
    hdr.height = static_cast<std::uint32_t>(vpar->height);
    AVRational fr = vs->avg_frame_rate;
    if (fr.num <= 0 || fr.den <= 0) fr = vs->r_frame_rate;
    if (fr.num > 0 && fr.den > 0) {
        hdr.fps_num = static_cast<std::uint32_t>(fr.num);
        hdr.fps_den = static_cast<std::uint32_t>(fr.den);
    }
    std::random_device rd;
    hdr.xor_seed = (static_cast<std::uint64_t>(rd()) << 32) | rd();

    if (audioAac) {
        hdr.audio_codec        = kAudioCodecAac;
        hdr.audio_sample_rate  = static_cast<std::uint32_t>(apar->sample_rate);
        hdr.audio_channels     = static_cast<std::uint16_t>(apar->ch_layout.nb_channels);
    }

    Writer writer;
    if (const Err e = Writer::create(utf8_fap, hdr, writer); e != Err::Ok) {
        result.err = e;
        result.message = "FapWriter::create 失败";
        return result;
    }

    // ASC 首包（avcodec extradata，2~5 字节）——建解码器必需
    if (audioAac && apar->extradata && apar->extradata_size > 0) {
        if (const Err e = writer.writeAudio(0, apar->extradata,
                                            static_cast<std::size_t>(apar->extradata_size),
                                            true);
            e != Err::Ok) {
            result.err = e;
            result.message = "写 ASC 首包失败";
            return result;
        }
    }

    AVPacket* pkt = av_packet_alloc();
    if (!pkt) {
        result.err = Err::Io;
        result.message = "av_packet_alloc 失败";
        return result;
    }
    struct PktGuard {
        AVPacket* p;
        ~PktGuard() { av_packet_free(&p); }
    } pktGuard{pkt};

    std::uint64_t videoCount = 0;
    std::uint64_t audioCount = 0;
    std::int64_t lastVideoUs = -1;
    while (av_read_frame(fmt, pkt) >= 0) {
        const int si = pkt->stream_index;
        if (si == vi) {
            const std::int64_t us = pktPtsUs(*pkt, vs);
            const std::int64_t pts = us >= 0 ? us
                                             : lastVideoUs < 0
                                                   ? 0
                                                   : lastVideoUs;  // 极端 NOPTS 兜底
            lastVideoUs = pts;
            if (const Err e = writer.writeFrame(pts, pkt->data,
                                                static_cast<std::size_t>(pkt->size));
                e != Err::Ok) {
                result.err = e;
                result.message = "写视频帧失败（帧 " + std::to_string(videoCount) + "）";
                return result;
            }
            ++videoCount;
        } else if (ai >= 0 && si == ai) {
            const std::int64_t us = pktPtsUs(*pkt, as);
            if (const Err e = writer.writeAudio(us < 0 ? 0 : us, pkt->data,
                                                static_cast<std::size_t>(pkt->size));
                e != Err::Ok) {
                result.err = e;
                result.message = "写音频帧失败（帧 " + std::to_string(audioCount) + "）";
                return result;
            }
            ++audioCount;
        }
        av_packet_unref(pkt);
    }

    if (const Err e = writer.finish(); e != Err::Ok) {
        result.err = e;
        result.message = "FapWriter::finish 失败";
        return result;
    }

    result.err = Err::Ok;
    return result;
}

}  // namespace fap
