// ============================================================================
//  BenchCpu.hpp —— CPU 解码基准（display 播放链路对应项）
// ============================================================================
#pragma once

#include "BenchReport.hpp"

namespace bench {

/// 跑全部 CPU 测试并追加进 report.cpu_tests（含评分与场景依据）。
/// \param seconds_per_test 每项测量时长（秒；预热另外 ~0.3s）
void runCpuTests(Report& report, double seconds_per_test);

/// 真实 .fap 素材解码基准（--fap 模式）：FapReader（播放端同源）读真实
/// 比特流 + 生产同款 HapDecode，串行 + 4/8 路并行。真实 Snappy 码流结构
/// （长短拷贝混杂）是最保守的解码工作量口径——合成载荷（纯随机走
/// Snappy 字面快路径 / 低熵走长拷贝快路径）都测不出真实流形态。
/// 结果追加进 cpu_tests 并设置 report.fap_mode/fap_info/fap_fps。
/// \return false = 打开/读取/解码失败（已写入失败项，调用方提示后继续）
bool runFapDecodeTests(Report& report, double seconds_per_test,
                       const std::string& fap_path);

} // namespace bench
