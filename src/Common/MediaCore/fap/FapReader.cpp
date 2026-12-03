// ============================================================================
//  FapReader 实现 —— 见 FapReader.hpp 与设计文档 §3/§4
// ============================================================================

#include "FapReader.hpp"

#include "runtime/AssetPath.hpp"  // ms::u8Path：UTF-8 路径进 filesystem 铁律

namespace fap {

namespace {

/// 读头部并结构校验（open/probe 共用）；成功时 file 定位在 96B 之后
Err readAndValidateHeader(std::ifstream& file, Header& hdr) {
    std::uint8_t head[kHeaderSize];
    file.read(reinterpret_cast<char*>(head), kHeaderSize);
    if (!file) return Err::Truncated;

    if (std::memcmp(head, kMagic, 8) != 0) return Err::BadMagic;
    if (getU32(head + 0x08) != kHeaderSize) return Err::BadHeaderSize;
    if (getU16(head + 0x0C) != kVersion) return Err::BadVersion;

    deserializeHeader(head, hdr);
    return Err::Ok;
}

}  // namespace

Err Reader::open(const std::string& utf8_path, Reader& out) {
    out = Reader{};  // 重置目标

    out.file_.open(ms::u8Path(utf8_path), std::ios::binary);
    if (!out.file_.is_open()) return Err::Io;

    out.file_.seekg(0, std::ios::end);
    out.file_size_ = static_cast<std::uint64_t>(out.file_.tellg());
    out.file_.seekg(0, std::ios::beg);
    if (out.file_.fail()) return Err::Io;

    const Err he = readAndValidateHeader(out.file_, out.hdr_);
    if (he != Err::Ok) return he;

    // 偏移表求和/越界校验：文件比索引声明的小 → Truncated；表本身越界 → Truncated
    auto tableFits = [&](std::uint64_t offset, std::uint32_t len) {
        return len == 0 || (offset >= kHeaderSize && offset + len <= out.file_size_);
    };
    if (!tableFits(out.hdr_.index_offset, out.hdr_.index_len) ||
        !tableFits(out.hdr_.audio_index_offset, out.hdr_.audio_index_len))
        return Err::Truncated;

    // 声明的 index_len 必须与 frame_count 自洽
    if (out.hdr_.index_len != out.hdr_.frame_count * 8u ||
        out.hdr_.audio_index_len != out.hdr_.audio_frame_count * 8u)
        return Err::IndexCorrupt;

    // 有音轨却没给索引 → 头部自洽校验失败
    if (headerAudioCodec(out.hdr_) != kAudioCodecNone && out.hdr_.audio_frame_count == 0)
        return Err::IndexCorrupt;

    // 读双偏移表
    auto loadTable = [&](std::uint64_t offset, std::uint32_t len,
                         std::vector<std::uint64_t>& table) -> Err {
        table.clear();
        if (len == 0) return Err::Ok;
        table.resize(len / 8u);
        out.file_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        for (auto& v : table) {
            std::uint8_t b[8];
            out.file_.read(reinterpret_cast<char*>(b), 8);
            if (!out.file_) return Err::Truncated;
            v = getU64(b);
            // 单条 chunk 偏移必须指向文件头之后的合法 chunk 区域
            if (v < kHeaderSize || v + kChunkHeaderSize > out.file_size_)
                return Err::IndexCorrupt;
        }
        return Err::Ok;
    };

    if (const Err e = loadTable(out.hdr_.index_offset, out.hdr_.index_len,
                                out.video_offsets_);
        e != Err::Ok)
        return e;
    if (const Err e = loadTable(out.hdr_.audio_index_offset, out.hdr_.audio_index_len,
                                out.audio_offsets_);
        e != Err::Ok)
        return e;

    out.video_cursor_ = 0;
    out.audio_cursor_ = 0;
    return Err::Ok;
}

Err Reader::readChunk(bool video, std::uint64_t chunk_index,
                      std::vector<std::uint8_t>& payload, std::int64_t& pts_us,
                      std::uint32_t& flags) {
    const std::vector<std::uint64_t>& table = video ? video_offsets_ : audio_offsets_;
    if (chunk_index >= table.size()) return Err::BadFrame;

    const std::uint64_t off = table[chunk_index];
    if (off + kChunkHeaderSize > file_size_) return Err::IndexCorrupt;

    file_.seekg(static_cast<std::streamoff>(off), std::ios::beg);
    std::uint8_t ch[kChunkHeaderSize];
    file_.read(reinterpret_cast<char*>(ch), kChunkHeaderSize);
    if (!file_) return Err::Truncated;

    const std::uint32_t size = getU32(ch + 0x00);
    pts_us  = static_cast<std::int64_t>(getU64(ch + 0x04));
    flags   = getU32(ch + 0x0C);

    if (size == 0 || size > kMaxChunkPayload) return Err::BadFrame;
    if (off + kChunkHeaderSize + size > file_size_) return Err::Truncated;

    payload.resize(size);
    file_.read(reinterpret_cast<char*>(payload.data()), static_cast<std::streamsize>(size));
    if (!file_) return Err::Truncated;

    // XOR 还原前 8 字节（mask = xor_seed ^ 本轨 chunk 序号，各轨独立）
    std::uint8_t mask[kXorLen];
    xorMaskFor(hdr_.xor_seed, chunk_index, mask);
    const std::size_t n = size < kXorLen ? size : kXorLen;
    for (std::size_t i = 0; i < n; ++i) payload[i] ^= mask[i];

    // 视频帧早失败：还原后应为合法 Hap 顶层 section（FFmpeg packet 同构），
    // 防脏数据流入 HapDecode
    if (video && !hapTopSectionOk(hdr_.codec_variant, payload.data(), payload.size()))
        return Err::BadFrame;

    return Err::Ok;
}

Err Reader::nextFrame(std::vector<std::uint8_t>& payload, std::int64_t& pts_us) {
    payload.clear();
    pts_us = -1;
    if (video_cursor_ >= hdr_.frame_count) return Err::Ok;  // 耗尽
    std::uint32_t flags = 0;
    const Err e = readChunk(true, video_cursor_, payload, pts_us, flags);
    if (e == Err::Ok) ++video_cursor_;
    return e;
}

Err Reader::nextAudio(std::vector<std::uint8_t>& payload, std::int64_t& pts_us,
                      bool& is_asc) {
    payload.clear();
    pts_us = -1;
    is_asc = false;
    if (headerAudioCodec(hdr_) == kAudioCodecNone) return Err::Ok;  // 无音轨
    if (audio_cursor_ >= hdr_.audio_frame_count) return Err::Ok;    // 耗尽
    std::uint32_t flags = 0;
    const Err e = readChunk(false, audio_cursor_, payload, pts_us, flags);
    if (e == Err::Ok) {
        ++audio_cursor_;
        is_asc = (flags & kChunkFlagAsc) != 0;
    }
    return e;
}

Err Reader::frameAt(std::uint32_t index, std::vector<std::uint8_t>& payload,
                    std::int64_t& pts_us) {
    payload.clear();
    pts_us = -1;
    if (index >= hdr_.frame_count) return Err::BadFrame;
    std::uint32_t flags = 0;
    const Err e = readChunk(true, index, payload, pts_us, flags);
    if (e == Err::Ok) video_cursor_ = index + 1;  // 随机读后顺序读从 index+1 继续
    return e;
}

void Reader::rewind() noexcept {
    video_cursor_ = 0;
    audio_cursor_ = 0;
}

Err Reader::probe(const std::string& utf8_path, Header& out) {
    std::ifstream file(ms::u8Path(utf8_path), std::ios::binary);
    if (!file.is_open()) return Err::Io;
    return readAndValidateHeader(file, out);
}

}  // namespace fap
