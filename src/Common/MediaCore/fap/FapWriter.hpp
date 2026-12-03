#pragma once
// ============================================================================
//  FapWriter —— .fap 一次性顺序写（转码/remux 专用，非线程安全）
//  契约：docs/fap容器库详细设计_2026-11-30.md §4
//
//  用法（单遍流式）：
//    Writer w;
//    if (fap::Writer::create(utf8_path, meta, w) != Err::Ok) ...;
//    w.writeFrame(pts_us, hap_packet, size);            // 视频轨（先写完）
//    w.writeAudio(pts_us, aac_frame, size);             // 音频轨（后写）
//    w.finish();                                        // 追加双偏移表 + 回填头
//  析构未 finish 则补 finish（RAII 兜底，错误忽略）。
//
//  chunk 顺序与轨无关（偏移表显式寻址）；路径为 UTF-8 字节流，进
//  ofstream 前过 ms::u8Path()（MSVC ACP 陷阱铁律）。
// ============================================================================

#include <cstdint>
#include <fstream>
#include <vector>

#include "FapTypes.h"

namespace fap {

class Writer {
public:
    Writer() = default;
    Writer(Writer&&) noexcept = default;
    Writer& operator=(Writer&&) noexcept = default;
    Writer(const Writer&)            = delete;
    Writer& operator=(const Writer&) = delete;

    /// 打开文件并写 96B 头部（各计数/索引先置 0 占位）。meta 中
    /// frame_count / duration_us / index_* / audio_frame_count / audio_index_*
    /// 由 finish() 回填，create 时忽略调用方传入值。
    static Err create(const std::string& utf8_path, const Header& meta, Writer& out);

    /// 写视频帧：自动记偏移、做 XOR 置换；chunk 序号由内部计数。
    Err writeFrame(std::int64_t pts_us, const std::uint8_t* data, std::size_t len);

    /// 写音频 chunk（AAC raw 帧）。is_asc=true 时 flags bit0 置位标记
    /// AudioSpecificConfig 配置帧——强制为首包（audio 游标非 0 时拒绝）。
    Err writeAudio(std::int64_t pts_us, const std::uint8_t* data, std::size_t len,
                   bool is_asc = false);

    /// 追加两份偏移表（先视频后音频）+ 回填头部双轨计数字段；幂等。
    /// duration_us = max(视频尾帧 pts + 帧跨度, 音频尾包 pts + 1024 样本跨度)。
    Err finish();

    /// 未 finish 则析构内补 finish（RAII 兜底）
    ~Writer();

    bool isOpen() const noexcept { return file_.is_open() && !finished_; }

private:
    /// 双轨共用写路径：记偏移 → 写 16B chunk 头 → XOR 置换 payload → 追加
    Err writeChunk(std::vector<std::uint64_t>& offsets, std::int64_t pts_us,
                   const std::uint8_t* data, std::size_t len, std::uint32_t flags);

    std::ofstream file_;
    Header hdr_{};
    std::vector<std::uint64_t> video_offsets_;
    std::vector<std::uint64_t> audio_offsets_;
    std::int64_t last_video_pts_ = -1;
    std::int64_t last_audio_pts_ = -1;
    bool finished_ = false;
};

}  // namespace fap
