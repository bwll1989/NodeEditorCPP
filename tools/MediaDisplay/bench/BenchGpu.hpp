// ============================================================================
//  BenchGpu.hpp —— GPU 渲染/上传基准（display GL 合成链路对应项）
// ============================================================================
#pragma once

#include "BenchReport.hpp"

namespace bench {

/// 跑全部 GPU 测试并追加进 report.gpu_tests。
/// GL 上下文创建失败 → 只追加一条 gl_init 失败项并置 report.gl_ok=false。
void runGpuTests(Report& report, double seconds_per_test);

} // namespace bench
