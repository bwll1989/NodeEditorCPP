declare name "Compressor";
declare version "1.0";

//==================================================
// 立体声压缩器（Compressor）
// 基于标准库 co.compressor_stereo（JOS 经典设计）
// 立体声联动：左右电平取最大值统一计算增益，保持声像稳定
// 输入: 2 通道（立体声）
// 输出: 2 通道
//==================================================

import("stdfaust.lib");

ratio = hslider(
    "[1]Ratio",
    4.0,   // 默认 4:1
    1.0,   // 1 = 不压缩
    20.0,
    0.1
) : si.smoo;

thresh = hslider(
    "[2]Threshold[dB]",
    -18.0,  // 默认 -18 dB
    -60.0,
    0.0,    // 0 dB = 满电平
    0.5
) : si.smoo;

att = hslider(
    "[3]Attack[ms]",
    10.0,   // 默认 10 ms
    0.1,
    200.0,
    0.1
) / 1000.0;

rel = hslider(
    "[4]Release[ms]",
    150.0,  // 默认 150 ms
    5.0,
    2000.0,
    1.0
) / 1000.0;

// 补偿压缩造成的电平损失
makeup = hslider(
    "[5]Makeup[dB]",
    0.0,
    -12.0,
    +24.0,
    0.1
) : si.smoo;

process(L, R) = co.compressor_stereo(ratio, thresh, att, rel, L, R)
             : par(i, 2, *(ba.db2linear(makeup)));
