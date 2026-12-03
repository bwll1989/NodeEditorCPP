#pragma once
// ============================================================================
//  FapReader —— .fap 只读（播放端 / 探测共用，非线程安全）
//  契约：docs/fap容器库详细设计_2026-11-30.md §4
//
//  · 视频/音频游标独立（同一文件双轨并行消费互不干扰）；
//  · nextFrame/nextAudio 耗尽（或无音轨首调）→ payload 空 + pts=-1 + Ok；
//  · frameAt(index) 随机读后 nextFrame 从 index+1 继续（seek 用）；
//  · 所有读出 payload 已还原 XOR；
//  · 路径为 UTF-8 字节流，进 ifstream 前过 ms::u8Path()。
// ============================================================================

#include <cstdint>
#include <fstream>
#include <vector>

#include "FapTypes.h"

namespace fap {

class Reader {
public:
    Reader() = default;
    Reader(Reader&&) noexcept = default;
    Reader& operator=(Reader&&) noexcept = default;
    Reader(const Reader&)            = delete;
    Reader& operator=(const Reader&) = delete;

    /// 打开并校验：magic/version/header_size → 读双偏移表 → 求和/越界校验。
    static Err open(const std::string& utf8_path, Reader& out);

    const Header& header() const noexcept { return hdr_; }

    /// 视频轨顺序读；耗尽 → payload 空 + pts=-1
    Err nextFrame(std::vector<std::uint8_t>& payload, std::int64_t& pts_us);

    /// 音频轨顺序读（游标独立）；无音轨首调即 payload 空 + pts=-1；
    /// is_asc 出参标记 AudioSpecificConfig 帧（建 avcodec extradata 用）。
    Err nextAudio(std::vector<std::uint8_t>& payload, std::int64_t& pts_us, bool& is_asc);

    /// 视频随机读（seek 用）；index 越界 → BadFrame；
    /// 成功后 nextFrame 从 index+1 继续。
    Err frameAt(std::uint32_t index, std::vector<std::uint8_t>& payload,
                std::int64_t& pts_us);

    /// 双轨游标归零
    void rewind() noexcept;

    /// 轻量探测（display 端 media_library 时长用）：只读 96B 头部并校验
    static Err probe(const std::string& utf8_path, Header& out);

private:
    /// 按偏移表读一个 chunk 并还原 XOR；video=true 时 hapTopSectionOk 校验
    Err readChunk(bool video, std::uint64_t chunk_index,
                  std::vector<std::uint8_t>& payload, std::int64_t& pts_us,
                  std::uint32_t& flags);

    std::ifstream file_;
    Header hdr_{};
    std::vector<std::uint64_t> video_offsets_;
    std::vector<std::uint64_t> audio_offsets_;
    std::uint64_t video_cursor_ = 0;
    std::uint64_t audio_cursor_ = 0;
    std::uint64_t file_size_ = 0;
};

}  // namespace fap
