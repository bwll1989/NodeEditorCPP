#pragma once
// ============================================================================
//  FapRemux —— ffmpeg HAP 产物 MOV → .fap 包级 remux（S2）
//  契约：docs/fap容器库详细设计_2026-11-30.md
//
//  定位：导入链 VideoTranscoder 已用 ffmpeg.exe 把任意视频转成
//  Hap5(DXT5)+AAC 的 .mov；本函数把该 .mov 的 packet 原样搬进 .fap——
//  帧数据零转换、零重编码（libavformat 读 → FapWriter 写）。
//
//  守卫：
//  · 视频流必须为 HAP 编码（codec_id=AV_CODEC_ID_HAP），非 HAP 拒绝
//    （防止把 H.264 搬进 .fap 导致播放端无法解码）；
//  · 音轨 AAC → packet copy（extradata 作 ASC 首包）；非 AAC → 丢弃
//    并记入 message（正常导入链音轨恒 AAC：copy 失败已回退 aac 编码）。
//
//  在 MediaCore（已链 FFmpeg）内实现，主程序/编辑器与 display 同链一份。
//  路径均为 UTF-8 字节流；FFmpeg Windows 端内部按 UTF-8→宽字符打开文件，
//  不经过 std::filesystem，无 ACP 陷阱。
// ============================================================================

#include <string>

#include "FapTypes.h"

namespace fap {

struct RemuxResult {
    Err err = Err::Ok;
    std::string message;  // 人读诊断（成功且无丢弃时为空）
};

/// remux：utf8_mov（ffmpeg HAP 产物）→ utf8_fap。目标存在则覆盖。
RemuxResult remuxMovToFap(const std::string& utf8_mov, const std::string& utf8_fap);

}  // namespace fap
