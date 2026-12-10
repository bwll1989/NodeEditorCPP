//
// Created by WuBin on 2026/12/10.
// SyncData v2：SMPTE timecode 双向转换（TC 视图 ↔ D0 正典连续秒）。
//
// ============================================================================
// 【设计立场（syncdata-v2-design.md §3.4 R4）】
//   - D0 正典/TC 视图分离，量化误差归视图产出方；
//   - TimeBase{num,den} 有理数帧率（30000/1001 非 29.97）；
//     sec = frame × den / num，整数域计算为主，避免浮点累积；
//   - DF/NDF 只是 TimeBase 编码分支：DF 仅编码差异，tcToSec 按标准 DF
//     规则还原连续帧号再除真实帧率，D0 无感；
//   - 输入侧误差（LTC 相位抖动/MTC ¼帧粒度）由解码节点 latencySec 申报，
//     从机统一补偿；输出侧 secToTc llround ≤0.5 帧归发生器，不补偿；
//   - 帧率协商只在 TC 视图：发生器输出帧率是自身属性，与源不一致=视图
//     转换（D0 无损透传）；
//   - LTC 回绕：24h 窗口检测（wrapAwareSec）；setOrigin 定原点，原点
//     变更=源侧 Locate。
// ============================================================================
#pragma once

#include "../DataTypesExport.h"
#include "SyncChannel.h"
#include "SyncExpected.h"

namespace NodeDataTypes {
namespace syncv2 {

/// SMPTE timecode 视图（时:分:秒:帧，DF/NDF 语义由 TimeBase 决定）
struct DATATYPES_EXPORT TcStamp {
    int hours   = 0;
    int minutes = 0;
    int seconds = 0;
    int frames  = 0;
    friend bool operator==(const TcStamp& a, const TcStamp& b)
    {
        return a.hours == b.hours && a.minutes == b.minutes
            && a.seconds == b.seconds && a.frames == b.frames;
    }
};

/// TC 转换错误（SyncExpected.h Result 模板的错误面）
enum class TcError : quint8 {
    InvalidTimeBase,   ///< TimeBase 非法（num/den ≤0，或 DF 用在不允许的帧率上）
    InvalidStamp,      ///< TC 视图字段越界（分≥60/秒≥60/帧越带）
    NegativeTime,      ///< 秒值为负
    OutOfRange,        ///< 秒值超出 24h TC 窗口
};

/**
 * @brief SMPTE timecode 编解码器（DF/NDF 双向转换 + 24h 回绕 + 原点）
 * 静态纯转换无状态；回绕/原点成员态仅供 LTC/MTC 解码节点持有一个实例使用。
 */
class DATATYPES_EXPORT SmpteCodec {
public:
    // ---- 纯转换（无状态） ----

    /// TC 视图 → D0 连续秒（DF 按标准规则还原连续帧号再除真实帧率；
    /// NDF 直接 totalSeconds + f×den/num）
    static expected<double, TcError> tcToSec(const TcStamp& stamp, const TimeBase& tc);

    /// D0 连续秒 → TC 视图（llround ≤0.5 帧量化归发生器，不补偿；
    /// 超出 [0,24h) 返回 OutOfRange）
    static expected<TcStamp, TcError> secToTc(double sec, const TimeBase& tc);

    /// TimeBase 合法性校验（DF 仅允许 30000/1001、24000/1001）
    static expected<void, TcError> validateTimeBase(const TimeBase& tc);

    // ---- 24h 回绕 / 原点（成员态，解码节点使用） ----

    /// 24h 回绕窗口检测：以 lastSec 为基准，把 TC 日内秒 unwrapped 到
    /// lastSec ±12h 邻域内的连续值（前跳/回绕均覆盖）。纯函数。
    static double wrapAwareSec(double tcDaySec, double lastSec);

    /// 定原点：D0 传输秒 = unwrapped 日内秒 − originSec。
    /// 原点变更=源侧 Locate（从机按 Locate 语义忠实跳位）。
    void setOrigin(double originSec) { m_originSec = originSec; }
    double originSec() const { return m_originSec; }

private:
    double m_originSec = 0;   ///< D0 原点对应的日内秒
};

} // namespace syncv2
} // namespace NodeDataTypes
