// ============================================================================
//  FapWriter 实现 —— 见 FapWriter.hpp 与设计文档 §3/§4
// ============================================================================

#include "FapWriter.hpp"

#include "runtime/AssetPath.hpp"  // ms::u8Path：UTF-8 路径进 filesystem 铁律

namespace fap {

namespace {

/// 视频帧跨度（微秒）：fps 有效时 = 1e6 × den / num，否则 0
std::int64_t videoFrameSpanUs(const Header& h) noexcept {
    if (h.fps_num == 0 || h.fps_den == 0) return 0;
    return static_cast<std::int64_t>(
        (1000000.0 * static_cast<double>(h.fps_den)) / static_cast<double>(h.fps_num) + 0.5);
}

/// AAC 帧跨度：每帧 1024 样本（AudioSpecificConfig 固定），无采样率则 0
std::int64_t aacFrameSpanUs(const Header& h) noexcept {
    if (headerAudioCodec(h) != kAudioCodecAac || h.audio_sample_rate == 0) return 0;
    return static_cast<std::int64_t>(
        (1024.0 * 1000000.0) / static_cast<double>(h.audio_sample_rate) + 0.5);
}

}  // namespace

Err Writer::create(const std::string& utf8_path, const Header& meta, Writer& out) {
    out = Writer{};  // 重置目标（幂等：覆盖持有中的旧句柄）

    Header hdr = meta;
    hdr.frame_count        = 0;
    hdr.duration_us        = 0;
    hdr.index_offset       = 0;
    hdr.index_len          = 0;
    hdr.audio_frame_count  = 0;
    hdr.audio_index_offset = 0;
    hdr.audio_index_len    = 0;

    out.file_.open(ms::u8Path(utf8_path), std::ios::binary | std::ios::trunc);
    if (!out.file_.is_open()) return Err::Io;

    std::uint8_t head[kHeaderSize];
    serializeHeader(hdr, head);
    out.file_.write(reinterpret_cast<const char*>(head), kHeaderSize);
    if (!out.file_) return Err::Io;

    out.hdr_            = hdr;
    out.last_video_pts_ = -1;
    out.last_audio_pts_ = -1;
    out.finished_       = false;
    return Err::Ok;
}

Err Writer::writeChunk(std::vector<std::uint64_t>& offsets, std::int64_t pts_us,
                       const std::uint8_t* data, std::size_t len,
                       std::uint32_t flags) {
    if (!file_.is_open() || finished_) return Err::NotOpen;
    if (data == nullptr || len == 0 || len > kMaxChunkPayload) return Err::BadFrame;

    file_.seekp(0, std::ios::end);
    const auto off = static_cast<std::uint64_t>(file_.tellp());
    if (file_.fail()) return Err::Io;

    // 16B chunk 头（不 XOR）：size + pts_us + flags
    std::uint8_t ch[kChunkHeaderSize];
    putU32(ch + 0x00, static_cast<std::uint32_t>(len));
    putU64(ch + 0x04, static_cast<std::uint64_t>(pts_us));
    putU32(ch + 0x0C, flags);
    file_.write(reinterpret_cast<const char*>(ch), kChunkHeaderSize);

    // payload 前 8 字节 XOR 置换（mask = xor_seed ^ 本轨 chunk 序号）
    const std::uint64_t chunk_index = offsets.size();
    std::uint8_t mask[kXorLen];
    xorMaskFor(hdr_.xor_seed, chunk_index, mask);
    const std::size_t n = len < kXorLen ? len : kXorLen;
    std::uint8_t head8[kXorLen];
    for (std::size_t i = 0; i < n; ++i) head8[i] = data[i] ^ mask[i];
    file_.write(reinterpret_cast<const char*>(head8), static_cast<std::streamsize>(n));
    if (len > kXorLen)
        file_.write(reinterpret_cast<const char*>(data + kXorLen),
                    static_cast<std::streamsize>(len - kXorLen));
    if (!file_) return Err::Io;

    offsets.push_back(off);
    return Err::Ok;
}

Err Writer::writeFrame(std::int64_t pts_us, const std::uint8_t* data, std::size_t len) {
    const Err e = writeChunk(video_offsets_, pts_us, data, len, 0);
    if (e == Err::Ok) last_video_pts_ = pts_us;
    return e;
}

Err Writer::writeAudio(std::int64_t pts_us, const std::uint8_t* data, std::size_t len,
                       bool is_asc) {
    // ASC 强制为首包（播放侧取首包作 avcodec extradata）
    if (is_asc && !audio_offsets_.empty()) return Err::BadFrame;
    const std::uint32_t flags = is_asc ? kChunkFlagAsc : 0u;
    const Err e = writeChunk(audio_offsets_, pts_us, data, len, flags);
    if (e == Err::Ok) last_audio_pts_ = pts_us;
    return e;
}

Err Writer::finish() {
    if (finished_) return Err::Ok;  // 幂等
    if (!file_.is_open()) return Err::NotOpen;

    file_.seekp(0, std::ios::end);

    // 视频偏移表
    hdr_.frame_count = static_cast<std::uint32_t>(video_offsets_.size());
    hdr_.index_len   = hdr_.frame_count * 8u;
    if (hdr_.frame_count > 0) {
        hdr_.index_offset = static_cast<std::uint64_t>(file_.tellp());
        for (const std::uint64_t off : video_offsets_) {
            std::uint8_t b[8];
            putU64(b, off);
            file_.write(reinterpret_cast<const char*>(b), 8);
        }
    } else {
        hdr_.index_offset = 0;
    }

    // 音频偏移表（无音轨则不存在，audio_index_offset=0）
    hdr_.audio_frame_count = static_cast<std::uint32_t>(audio_offsets_.size());
    hdr_.audio_index_len   = hdr_.audio_frame_count * 8u;
    if (hdr_.audio_frame_count > 0) {
        hdr_.audio_index_offset = static_cast<std::uint64_t>(file_.tellp());
        for (const std::uint64_t off : audio_offsets_) {
            std::uint8_t b[8];
            putU64(b, off);
            file_.write(reinterpret_cast<const char*>(b), 8);
        }
    } else {
        hdr_.audio_index_offset = 0;
    }
    if (!file_) return Err::Io;

    // duration_us：双轨尾包时刻 + 各自帧跨度，取较大者
    std::int64_t duration = 0;
    if (last_video_pts_ >= 0)
        duration = last_video_pts_ + videoFrameSpanUs(hdr_);
    if (last_audio_pts_ >= 0) {
        const std::int64_t ad = last_audio_pts_ + aacFrameSpanUs(hdr_);
        if (ad > duration) duration = ad;
    }
    hdr_.duration_us = duration;

    // 回填头部（Finish 时写双表回填）
    std::uint8_t head[kHeaderSize];
    serializeHeader(hdr_, head);
    file_.seekp(0, std::ios::beg);
    file_.write(reinterpret_cast<const char*>(head), kHeaderSize);
    file_.flush();
    if (!file_) return Err::Io;

    finished_ = true;
    return Err::Ok;
}

Writer::~Writer() {
    if (!finished_ && file_.is_open()) {
        finish();  // RAII 兜底，错误忽略
    }
}

}  // namespace fap
