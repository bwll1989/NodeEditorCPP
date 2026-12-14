declare name "Gain";
declare version "1.0";
declare author "WuBin";

//==================================================
// 增益（Gain）控制
// 输入: 2 通道（单通道输入也可以自动适配）
// 输出: 与输入相同通道数
// gainDB = -60 dB ~ +12 dB
//==================================================

import("stdfaust.lib");

gainDB = hslider(
    "[1]Gain[dB][style:knob]",
    0.0,    // 默认 0 dB（不改变音量）
    -60.0,  // 最小值
    +12.0,  // 最大值
    0.1     // 步进
) : si.smoo;

// dB 转线性增益
gainLin = ba.db2linear(gainDB);

process = _, _ : par(i, 2, gainLin * _);
