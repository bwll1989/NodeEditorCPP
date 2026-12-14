declare name "HighPass";
declare version "1.0";

//==================================================
// 高通滤波器（High Pass）
// 2 阶（12 dB/oct），可调截止频率和 Q 值（谐振）
// 输入: 2 通道（立体声）
// 输出: 2 通道
//==================================================

import("stdfaust.lib");

freq = hslider(
    "[1]Cutoff[Hz][style:knob]",
    1000.0,   // 默认 1 kHz
    20.0,     // 最小
    20000.0,  // 最大
    1.0       // 步进
) : si.smoo;

q = hslider(
    "[2]Q[style:knob]",
    0.707,  // 默认接近巴特沃斯，无谐振峰
    0.1,    // 最小
    10.0,   // 最大（大于 0.707 出现谐振峰）
    0.01
) : si.smoo;

// resonhp = 2 阶高通带角频率谐振；gain=1 时截止处增益约 1
hp = fi.resonhp(freq, q, 1.0);

process(L, R) = hp(L), hp(R);
