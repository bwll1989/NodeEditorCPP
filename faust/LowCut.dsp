declare name "LowCut";
declare version "1.0";

//==================================================
// 低切（Low Cut）
// 4 阶巴特沃斯（24 dB/oct），调音台 Low Cut 惯例
// 只保留截止频率一个参数，快速防喷麦/去隆隆声
// 输入: 2 通道（立体声）
// 输出: 2 通道
//==================================================

import("stdfaust.lib");

freq = hslider(
    "[1]Cutoff[Hz][style:knob]",
    80.0,   // 默认 80 Hz
    20.0,   // 最小
    500.0,  // 最大
    1.0     // 步进
) : si.smoo;

lowcut = fi.highpass(4, freq);

process(L, R) = lowcut(L), lowcut(R);
