#pragma once
// ============================================================================
//  fap —— Flow 专用视频容器（P0 私有格式）
//  契约文档：docs/fap容器库详细设计_2026-11-30.md（v4 终版）
//
//  定位：把 HAP 帧比特流（FFmpeg hap 编码器 packet，逐字节同构）从 MOV 容器
//  搬进只有 Flow 认识的私有容器。私有魔数 + 私有 chunk 布局 + XOR 置换
//  （抹掉 Hap section 头特征防雕刻），无密码学——三方工具打不开
//  也雕不出帧。
//
//  帧比特流形态铁律（2026-12-03 dump 实证）：FFmpeg hap 编码器 packet 本身
//  就是 Hap 帧（HapVideoDRAFT.md sectioned layout），以 section 头开头，
//  不携带 'Hap1'/'Hap5' fourcc——fourcc 只存在于 MOV 容器 stsd。
//
//  本头文件即格式文档：全小端、无 padding、手工序列化（不用 #pragma pack，
//  杜绝 Windows/Android 两端布局分歧）。FapTypes.h 无外部依赖。
//
//  字节级布局（§3）：
//    [文件头 96B = 视频区 64B + 音频区 32B]
//    [视频 chunk 0..N-1]（连续）
//    [音频 chunk 0..M-1]（连续，无音轨则不存在）
//    [视频偏移表 u64 × frame_count]
//    [音频偏移表 u64 × audio_frame_count]（无音轨则不存在）
//
//  chunk（16B 头统一）：size(4) + pts_us(8) + flags(4) + payload；
//  payload 前 8 字节经 XOR 置换：mask64 = xor_seed ^ chunk_index(LE64)，
//  stored[i] = payload[i] ^ mask[i mod 8]，i ∈ [0,8)，各轨序号独立。
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace fap {

// ---------------------------------------------------------------------------
// 格式常量
// ---------------------------------------------------------------------------
inline constexpr char kMagic[8] = {'F', 'A', 'P', 'V', '1', '\0', '\0', '\0'};

inline constexpr std::uint16_t kVersion    = 1;
inline constexpr std::uint32_t kHeaderSize = 96;       // 未来版本扩展锚点
inline constexpr std::uint32_t kChunkHeaderSize = 16;  // 每帧/每包 chunk 头

inline constexpr std::size_t kXorLen = 8;  // payload 前 8 字节 XOR 置换

// codec_variant：与 FFmpeg hap 编码器 codec_tag 对应
inline constexpr std::uint8_t kVariantHap1      = 1;  // DXT1
inline constexpr std::uint8_t kVariantHap5      = 2;  // DXT5+alpha（默认）
inline constexpr std::uint8_t kVariantHapQ      = 3;  // YCoCg（HapY）
inline constexpr std::uint8_t kVariantHapQAlpha = 4;  // HapQ + alpha 双 chunk

// audio_codec
inline constexpr std::uint8_t kAudioCodecNone = 0;
inline constexpr std::uint8_t kAudioCodecAac  = 1;

// 文件头 flags：bit0=encrypted（v2 预留，v1 恒 0）
inline constexpr std::uint32_t kHeaderFlagEncrypted = 0x1;

// chunk flags（音频轨）：bit0=1 表示 AudioSpecificConfig 配置帧（恒为首包），
// 播放侧取出作 avcodec extradata；视频轨 flags 恒 0。
inline constexpr std::uint32_t kChunkFlagAsc = 0x1;

// chunk payload 上限防御（4K Hap5 帧约数十 MB，512MB 远超合理值）
inline constexpr std::uint64_t kMaxChunkPayload = 512ull * 1024 * 1024;

// ---------------------------------------------------------------------------
// 错误码：一律返回 Err，不抛异常、不静默（MediaCore 风格）
// ---------------------------------------------------------------------------
enum class Err {
    Ok = 0,
    Io,             // 打开/读写失败
    BadMagic,       // 魔数不符（不是 .fap）
    BadVersion,     // 版本号不受支持
    BadHeaderSize,  // header_size ≠ 96
    Truncated,      // 文件比索引声明的小（求和校验失败）
    IndexCorrupt,   // 偏移表越界或回指错位
    BadFrame,       // chunk 头 size 异常 / XOR 还原后 section 头不合法 / 索引越界
    NotOpen,        // 未打开即操作 / 已 finish 后继续写
    AlreadyOpen,    // create/open 目标 Writer/Reader 已持有打开的文件
};

// ---------------------------------------------------------------------------
// 文件头（§3.1 全字段，POD，字段序与字节序一致便于对照）
// ---------------------------------------------------------------------------
struct Header {
    // 视频区（0x00..0x3F）
    std::uint8_t  codec_variant   = kVariantHap5;
    std::uint8_t  flags           = 0;             // bit0=encrypted（v2 预留）
    std::uint32_t width           = 0;             // 像素
    std::uint32_t height          = 0;
    std::uint32_t fps_num         = 0;             // 有理数帧率
    std::uint32_t fps_den         = 0;
    std::uint32_t frame_count     = 0;             // Finish 回填
    std::int64_t  duration_us     = 0;             // Finish 回填（双轨较大者）
    std::uint64_t xor_seed        = 0;             // CSPRNG，双轨共用
    std::uint64_t index_offset    = 0;             // Finish 回填（视频偏移表）
    std::uint32_t index_len       = 0;             // = frame_count×8（回填）

    // 音频区（0x40..0x5F）
    std::uint32_t audio_codec        = kAudioCodecNone;  // 仅低 8 位有效
    std::uint32_t audio_sample_rate  = 0;          // Hz（audio_codec=1 时有效）
    std::uint16_t audio_channels     = 0;
    std::uint32_t audio_frame_count  = 0;          // Finish 回填（含 ASC 首包）
    std::uint64_t audio_index_offset = 0;          // Finish 回填（无音轨=0）
    std::uint32_t audio_index_len    = 0;          // = audio_frame_count×8（回填）

    std::uint32_t reserved_4a     = 0;  // 0x4A 2B
    std::uint32_t reserved_5c     = 0;  // 0x5C 4B

    friend bool operator==(const Header& a, const Header& b) noexcept {
        return a.codec_variant == b.codec_variant && a.flags == b.flags &&
               a.width == b.width && a.height == b.height &&
               a.fps_num == b.fps_num && a.fps_den == b.fps_den &&
               a.frame_count == b.frame_count &&
               a.duration_us == b.duration_us && a.xor_seed == b.xor_seed &&
               a.index_offset == b.index_offset && a.index_len == b.index_len &&
               a.audio_codec == b.audio_codec &&
               a.audio_sample_rate == b.audio_sample_rate &&
               a.audio_channels == b.audio_channels &&
               a.audio_frame_count == b.audio_frame_count &&
               a.audio_index_offset == b.audio_index_offset &&
               a.audio_index_len == b.audio_index_len;
    }
    friend bool operator!=(const Header& a, const Header& b) noexcept {
        return !(a == b);
    }
};

// ---------------------------------------------------------------------------
// 小端手工序列化帮手（Writer/Reader/测试共用）
// ---------------------------------------------------------------------------
inline void putU16(std::uint8_t* p, std::uint16_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFF);
    p[1] = static_cast<std::uint8_t>(v >> 8);
}
inline void putU32(std::uint8_t* p, std::uint32_t v) noexcept {
    p[0] = static_cast<std::uint8_t>(v & 0xFF);
    p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}
inline void putU64(std::uint8_t* p, std::uint64_t v) noexcept {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF);
}
inline std::uint16_t getU16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}
inline std::uint32_t getU32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}
inline std::uint64_t getU64(const std::uint8_t* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return v;
}

// audio_codec 头里占 4B，语义上只有低 8 位枚举
inline std::uint8_t headerAudioCodec(const Header& h) noexcept {
    return static_cast<std::uint8_t>(h.audio_codec & 0xFF);
}

/// 序列化 96B 文件头（§3.1 精确偏移）
inline void serializeHeader(const Header& h, std::uint8_t out[kHeaderSize]) noexcept {
    std::memset(out, 0, kHeaderSize);
    std::memcpy(out + 0x00, kMagic, 8);
    putU32(out + 0x08, kHeaderSize);
    putU16(out + 0x0C, kVersion);
    out[0x0E] = h.codec_variant;
    out[0x0F] = h.flags;
    putU32(out + 0x10, h.width);
    putU32(out + 0x14, h.height);
    putU32(out + 0x18, h.fps_num);
    putU32(out + 0x1C, h.fps_den);
    putU32(out + 0x20, h.frame_count);
    putU64(out + 0x24, static_cast<std::uint64_t>(h.duration_us));
    putU64(out + 0x2C, h.xor_seed);
    putU64(out + 0x34, h.index_offset);
    putU32(out + 0x3C, h.index_len);
    putU32(out + 0x40, h.audio_codec);
    putU32(out + 0x44, h.audio_sample_rate);
    putU16(out + 0x48, h.audio_channels);
    // 0x4A 2B reserved
    putU32(out + 0x4C, h.audio_frame_count);
    putU64(out + 0x50, h.audio_index_offset);
    putU32(out + 0x58, h.audio_index_len);
    // 0x5C 4B reserved
}

/// 反序列化 96B 文件头；只做结构还原，magic/version 校验由调用方（Reader）做
inline void deserializeHeader(const std::uint8_t in[kHeaderSize], Header& h) noexcept {
    h.codec_variant = in[0x0E];
    h.flags         = in[0x0F];
    h.width         = getU32(in + 0x10);
    h.height        = getU32(in + 0x14);
    h.fps_num       = getU32(in + 0x18);
    h.fps_den       = getU32(in + 0x1C);
    h.frame_count   = getU32(in + 0x20);
    h.duration_us   = static_cast<std::int64_t>(getU64(in + 0x24));
    h.xor_seed      = getU64(in + 0x2C);
    h.index_offset  = getU64(in + 0x34);
    h.index_len     = getU32(in + 0x3C);
    h.audio_codec        = getU32(in + 0x40);
    h.audio_sample_rate  = getU32(in + 0x44);
    h.audio_channels     = getU16(in + 0x48);
    h.audio_frame_count  = getU32(in + 0x4C);
    h.audio_index_offset = getU64(in + 0x50);
    h.audio_index_len    = getU32(in + 0x58);
    h.reserved_4a        = getU16(in + 0x4A);
    h.reserved_5c        = getU32(in + 0x5C);
}

/// chunk 序号 → 8 字节 XOR 掩码：mask64 = xor_seed ^ chunk_index（LE64 语义，
/// 手工字节分解，不依赖机器端序）
inline void xorMaskFor(std::uint64_t xor_seed, std::uint64_t chunk_index,
                       std::uint8_t mask[kXorLen]) noexcept {
    const std::uint64_t m = xor_seed ^ chunk_index;
    for (int i = 0; i < 8; ++i)
        mask[i] = static_cast<std::uint8_t>((m >> (8 * i)) & 0xFF);
}

/// 读侧 BadFrame 判据：XOR 还原后 payload 必须是合法 Hap 帧顶层 section
/// （HapVideoDRAFT.md：section 头 = 前 3 字节 LE24 size，全 0 则升格 8 字节头
/// size=LE32；第 4 字节 = type）。校验 type 落在 codec_variant 对应白名单、
/// 且声明 size 与负载长度自洽（FFmpeg 每包恰好一个顶层 section）。
/// 早失败防脏数据流入 HapDecode。
inline bool hapTopSectionOk(std::uint8_t variant, const std::uint8_t* p,
                            std::size_t len) noexcept {
    if (len < 4) return false;
    const bool long_hdr = (p[0] | p[1] | p[2]) == 0;
    if (long_hdr && len < 8) return false;
    const std::size_t hdr = long_hdr ? 8u : 4u;
    const std::uint8_t type = p[3];
    const std::uint32_t declared =
        long_hdr
            ? getU32(p + 4)
            : static_cast<std::uint32_t>(p[0]) |
                  (static_cast<std::uint32_t>(p[1]) << 8) |
                  (static_cast<std::uint32_t>(p[2]) << 16);
    bool typeOk = false;
    switch (variant) {
        case kVariantHap1:  // RGB DXT1
            typeOk = (type == 0xAB || type == 0xBB || type == 0xCB);
            break;
        case kVariantHap5:  // RGBA DXT5
            typeOk = (type == 0xAE || type == 0xBE || type == 0xCE);
            break;
        case kVariantHapQ:  // Scaled YCoCg DXT5
            typeOk = (type == 0xAF || type == 0xBF || type == 0xCF);
            break;
        case kVariantHapQAlpha:  // 多图像容器 或 alpha-only
            typeOk = (type == 0x0D || type == 0xA1 || type == 0xB1 ||
                      type == 0xC1);
            break;
        default:
            return false;
    }
    if (!typeOk) return false;
    return declared == static_cast<std::uint32_t>(len - hdr);
}

}  // namespace fap
