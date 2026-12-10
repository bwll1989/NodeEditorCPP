//
// Created by WuBin on 2026/12/10.
// SmpteCodec 实现：整数域有理数计算为主，DF 补帧规则编解码严格互逆。
//
#include "SmpteCodec.h"

#include <algorithm>
#include <cmath>

namespace NodeDataTypes {
namespace syncv2 {

expected<void, TcError> SmpteCodec::validateTimeBase(const TimeBase& tc)
{
    if (tc.num <= 0 || tc.den <= 0 || tc.fps() <= 0.0 || tc.fps() > 1000.0)
        return unexpected(TcError::InvalidTimeBase);
    if (tc.dropFrame) {
        // DF 编码分支仅定义在 29.97 / 23.976（整数有理数形式 30000/1001、
        // 24000/1001）——其他帧率一律 NDF，拒绝静默错编
        const bool allowed = (tc.num == 30000 && tc.den == 1001)
                          || (tc.num == 24000 && tc.den == 1001);
        if (!allowed) return unexpected(TcError::InvalidTimeBase);
    }
    return {};
}

expected<double, TcError> SmpteCodec::tcToSec(const TcStamp& stamp, const TimeBase& tc)
{
    if (auto ok = validateTimeBase(tc); !ok) return unexpected(ok.error());

    // 帧位越界带 = 计时帧率（DF 按 30/24 计时，NDF 按真实 fps）
    const double nominalFps = tc.dropFrame ? double(llround(tc.fps())) : tc.fps();
    if (stamp.hours < 0 || stamp.hours >= 24
            || stamp.minutes < 0 || stamp.minutes >= 60
            || stamp.seconds < 0 || stamp.seconds >= 60
            || stamp.frames < 0
            || double(stamp.frames) >= nominalFps) {
        return unexpected(TcError::InvalidStamp);
    }

    const qint64 totalSeconds = qint64(stamp.hours) * 3600
                              + qint64(stamp.minutes) * 60 + stamp.seconds;

    if (tc.dropFrame) {
        // DF：按计时帧率（nominal）展开计数帧号，再扣除补帧还原连续帧号
        const qint64 nominal  = llround(tc.fps());              // 30 / 24
        const int    drop     = int(llround(double(nominal) / 15.0));  // 30→2, 24→2
        const qint64 counted  = totalSeconds * nominal + stamp.frames;
        const qint64 totalMinutes = totalSeconds / 60;
        const qint64 frameNumber  = counted - drop
                                  * (totalMinutes - totalMinutes / 10);
        // 连续帧号 ÷ 真实帧率 = D0 秒（有理数：frame × den / num）
        return double(frameNumber) * double(tc.den) / double(tc.num);
    }

    // NDF：sec = totalSeconds + f × den / num（fps 非整数也精确）
    return double(totalSeconds)
         + double(stamp.frames) * double(tc.den) / double(tc.num);
}

expected<TcStamp, TcError> SmpteCodec::secToTc(double sec, const TimeBase& tc)
{
    if (auto ok = validateTimeBase(tc); !ok) return unexpected(ok.error());
    if (sec < 0.0) return unexpected(TcError::NegativeTime);
    if (sec >= 86400.0) return unexpected(TcError::OutOfRange);

    if (!tc.dropFrame) {
        // NDF：总帧数（llround ≤0.5 帧量化归发生器），有理数除法分解
        const qint64 totalFrames = llround(sec * double(tc.num) / double(tc.den));
        const qint64 perMinNum = qint64(tc.num) * 60;   // 帧每分钟（分子）
        if (perMinNum % tc.den != 0)
            return unexpected(TcError::InvalidTimeBase);  // 分钟边界非整数帧，不支持
        const qint64 perMinute = perMinNum / tc.den;
        const qint64 totalMinutes = totalFrames / perMinute;
        const qint64 intoMinute   = totalFrames - totalMinutes * perMinute;
        TcStamp st;
        st.hours   = int(totalMinutes / 60);
        st.minutes = int(totalMinutes % 60);
        // 秒/帧用有理数分解（intoMinute × den / num 整数域）
        st.seconds = int(intoMinute * tc.den / tc.num);
        st.frames  = int(intoMinute - (qint64(st.seconds) * tc.num) / tc.den);
        return st;
    }

    // DF：连续帧号 → 计时帧号（把补帧加回去）→ 按 nominal 分解
    const qint64 nominal = llround(tc.fps());                     // 30 / 24
    const int    drop    = int(llround(double(nominal) / 15.0));  // 2
    const qint64 frameNumber = llround(sec * double(tc.num) / double(tc.den));
    const qint64 per10       = nominal * 600 - 9 * qint64(drop);  // 每 10 分钟实际帧数
    const qint64 d           = frameNumber / per10;
    const qint64 r           = frameNumber - d * per10;
    const qint64 perMinute   = nominal * 60 - drop;               // 整分钟实际帧数
    const qint64 inBlock     = std::min<qint64>(r / perMinute, 9);
    const qint64 counted     = frameNumber + qint64(drop) * (9 * d + inBlock);

    const qint64 totalMinutes  = counted / (nominal * 60);
    const qint64 intoMinute    = counted - totalMinutes * (nominal * 60);
    TcStamp st;
    st.hours   = int(totalMinutes / 60);
    st.minutes = int(totalMinutes % 60);
    st.seconds = int(intoMinute / nominal);
    st.frames  = int(intoMinute % nominal);
    return st;
}

double SmpteCodec::wrapAwareSec(double tcDaySec, double lastSec)
{
    // 以 lastSec 对 24h 取模为基准，把日内秒拉到 ±12h 邻域——
    // 前向回绕（23:59:59→00:00:00）与倒回均收敛到最近邻
    const double lastDay = std::fmod(lastSec, 86400.0);
    double delta = tcDaySec - lastDay;
    if (delta > 43200.0)  delta -= 86400.0;   // +12h 窗外：按回绕前处理
    if (delta < -43200.0) delta += 86400.0;   // −12h 窗外：按前向回绕补一天
    return lastSec + delta;
}

} // namespace syncv2
} // namespace NodeDataTypes
