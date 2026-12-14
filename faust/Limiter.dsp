declare name "Limiter";
declare version "1.0";

//==================================================
// 立体声限制器（Limiter）
// 基于标准库 co.limiter_lad_stereo（前视限制器）
// 前视延迟固定 5ms（编译期常量，标准库要求），
// 输出端"保险丝"：无论输入多猛，输出不超过 Ceiling
// 输入: 2 通道（立体声）
// 输出: 2 通道
//==================================================

import("stdfaust.lib");

// 前视延迟（秒）——必须是编译期常量，不可做旋钮
LD = 0.005;

// 输出上限（dB 转线性）
ceilDb = hslider(
    "[1]Ceiling[dB]",
    -1.0,   // 默认 -1 dBFS
    -24.0,
    0.0,
    0.1
) : si.smoo;

att = hslider(
    "[2]Attack[ms]",
    2.0,    // 默认 2 ms
    0.1,
    50.0,
    0.1
) / 1000.0;

hold = hslider(
    "[3]Hold[ms]",
    5.0,    // 默认 5 ms
    0.0,
    100.0,
    1.0
) / 1000.0;

rel = hslider(
    "[4]Release[ms]",
    100.0,  // 默认 100 ms
    5.0,
    1000.0,
    1.0
) / 1000.0;

process(L, R) = co.limiter_lad_stereo(
    LD, ba.db2linear(ceilDb), att, hold, rel, L, R);
