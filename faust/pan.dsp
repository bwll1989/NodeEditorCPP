declare name "StereoPan";
declare version "1.0";
declare author "WuBin";

//==================================================
// 立体声声像（Pan / Balance）控制
// 输入: 2 通道
// 输出: 2 通道
// pan = -1  -> 全部输出到左声道
// pan =  0  -> 保持原始声像
// pan = +1  -> 全部输出到右声道
//==================================================

import("stdfaust.lib");

pan = hslider(
    "[1]Pan[style:knob]",
    0.0,   // 默认值：居中
    -1.0,  // 最小值
    +1.0,  // 最大值
    0.01   // 步进
) : si.smoo;

// 声像系数（平滑过渡，避免切换时产生爆音）
coefL = 1.0 - max(0.0, pan);
coefR = 1.0 - max(0.0, -pan);

process(L, R) = L * coefL, R * coefR;
