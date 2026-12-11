// ============================================================================
//  BenchMain.cpp —— MergePlayerBench 显示端性能基准（硬件选型依据工具）
//
//  定位（2026-12-03 硬件选型需求）：display 端播放功能全链基准——
//  在部署机上跑一遍即得 CPU/GPU 评分与场景承载判定，回答"这台机器
//  能不能带动 display 播放、能带多大规模"。
//
//  【测试项全部与生产路径同源】
//    CPU：HapDecode（与 FfmpegMediaSource 同款调用）/ snappy 解压 /
//         sws_scale 转换 / 帧发布拷贝；
//    GPU：GlContextWGL 隐藏窗口 + GlRenderer 同款着色器/混合/压缩纹理
//         上传与离屏合成。
//
//  用法：
//    MergePlayerBench [--quick] [--seconds=<s>] [--json=<path>]
//                     [--fap=<真实素材.fap>]
//      --quick        快速模式（每项 1s，总计 ~30s；默认 2s ~60s）
//      --seconds=<s>  自定义每项测量时长（1~10）
//      --json=<path>  结果 JSON 落盘路径（默认 exe 同目录 bench_result.json）
//      --fap=<path>   追加真实素材解码基准（真实 Snappy 码流=最保守口径，
//                     选型判定以它为权威；推荐部署现场实际播放的 .fap）
//    退出码：0 = 结论 A/B（基础场景达标）；1 = 结论 C（基础不达标）；
//            2 = 参数错误 / 测试执行失败。
//
//  输出：
//    * 控制台人类可读报告（评分 + 场景判定表）；
//    * JSON 机器可读报告（导入表格/上层系统做批量硬件台账）。
// ============================================================================
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
// NOMINMAX 防 min/max 宏污染（工程坑——std::min 调用点会被宏打碎）
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <conio.h>    // _getch（双击运行结束后等按键）
#include <intrin.h>   // __cpuid（CPU 品牌串）
#include <windows.h>
#endif

#include "platform/ConsoleUtf8.hpp"

#include "bench/BenchCpu.hpp"
#include "bench/BenchGpu.hpp"
#include "bench/BenchReport.hpp"

namespace {

// ---------------------------------------------------------------------------
// cpuBrandString —— CPU 品牌（cpuid 0x80000002..4 标准品牌串）
// ---------------------------------------------------------------------------
std::string cpuBrandString() {
#ifdef _WIN32
    int info[4] = {};
    __cpuid(info, 0x80000000);
    if (static_cast<unsigned>(info[0]) < 0x80000004u) return "未知 CPU";
    char brand[49] = {};
    for (int i = 0; i < 3; ++i) {
        __cpuid(info, 0x80000002 + i);
        std::memcpy(brand + i * 16, info, 16);
    }
    brand[48] = '\0';
    // 首尾空格修剪（Intel 串常带前导空格）
    std::string s(brand);
    const auto b = s.find_first_not_of(' ');
    const auto e = s.find_last_not_of(' ');
    return (b == std::string::npos) ? "未知 CPU" : s.substr(b, e - b + 1);
#else
    return "未知 CPU";
#endif
}

void printUsage() {
    std::printf(
        "MergePlayerBench -- display performance benchmark (hardware selection basis) v1.1.0\n"
        "bench items share the display playback chain: HAP decode/sws convert/frame publish copy +\n"
        "DXT compressed texture upload/RGBA upload/multi-layer offscreen compose (GL 3.3 core).\n"
        "usage:\n"
        "  MergePlayerBench [--quick] [--seconds=<s>] [--json=<path>]\n"
        "                   [--fap=<real asset .fap>]\n"
        "    --quick        quick mode (1s per item, about 30s total)\n"
        "    --seconds=<s>  measurement seconds per item (1-10, default 2)\n"
        "    --json=<path>  JSON result path (default bench_result.json beside the exe)\n"
        "    --fap=<path>   add real-asset decode bench (a real Snappy bitstream is the most\n"
        "                   conservative metric and authoritative for selection; use the actual\n"
        "                   .fap played on site). Axes = bitrate Mbps + frame-gen stability spread\n"
        "    退出码: 0=达标(A/B)  1=基础不达标(C)  2=参数/执行错误\n");
}

} // namespace

int main(int argc, char** argv) {
    ms::platform::setupConsoleUtf8();

    // ---- 参数 ----------------------------------------------------------------
    double seconds_per_test = 2.0;
    std::filesystem::path json_path;
    std::string           fap_path;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--help" || a == "-h") {
            printUsage();
            return 0;
        } else if (a == "--quick") {
            seconds_per_test = 1.0;
        } else if (a.rfind("--seconds=", 0) == 0) {
            seconds_per_test = std::atof(a.c_str() + 10);
            if (seconds_per_test < 1.0 || seconds_per_test > 10.0) {
                std::fprintf(stderr, "error: --seconds must be 1-10\n");
                return 2;
            }
        } else if (a.rfind("--json=", 0) == 0) {
            json_path = a.substr(7);
        } else if (a.rfind("--fap=", 0) == 0) {
            fap_path = a.substr(6);
        } else if (a == "--fap" && i + 1 < argc) {
            fap_path = argv[++i];
        } else {
            std::fprintf(stderr, "unknown argument: %s (see --help)\n",
                         a.c_str());
            return 2;
        }
    }

    std::printf(
        "MergePlayerBench v1.1.0 -- bench start (%.1fs per item; CPU 6 items%s + "
        "GPU 6 items)\n\n",
        seconds_per_test, fap_path.empty() ? "" : " + 真实素材 3 项");

    bench::Report report;
    report.cpu_cores = static_cast<int>(std::thread::hardware_concurrency());
    report.cpu_name  = cpuBrandString();

    // ---- CPU 组 --------------------------------------------------------------
    std::printf("[1/2] CPU decode benchmark (HAP decode / sws convert / frame copy)...\n");
    bench::runCpuTests(report, seconds_per_test);

    // ---- 真实素材解码组（--fap；真实 Snappy 码流=最保守口径）------------------
    if (!fap_path.empty()) {
        std::printf("      real asset decode benchmark (%s)...\n", fap_path.c_str());
        if (!bench::runFapDecodeTests(report, seconds_per_test, fap_path))
            std::printf("      warning: real-asset test failed -- results include synthetic entries only\n");
    }

    // ---- GPU 组 --------------------------------------------------------------
    std::printf("[2/2] GPU compose benchmark (texture upload / multi-layer offscreen)...\n");
    bench::runGpuTests(report, seconds_per_test);

    // ---- 评分（权重表与 printReport 的展示语义同源）--------------------------
    report.cpu_score = bench::weightedScore(report.cpu_tests,
        std::vector<std::pair<const char*, double>>{
            {"hap_decode_1080p",      0.30},
            {"hap_decode_1080p_par4", 0.20},
            {"hap_decode_4k",         0.15},
            {"sws_1080p",             0.10},
            {"frame_publish",         0.10},
            // 帧生成稳定性（多路同步核心指标——仅 --fap 模式存在该 id，
            // 合成兜底模式自动按剩余权重归一）
            {"fap_stability_1x",      0.10},
            {"fap_stability_par4",    0.15},
        });
    report.gpu_score = bench::weightedScore(report.gpu_tests,
        std::vector<std::pair<const char*, double>>{
            {"dxt_upload_1080p",   0.20},
            {"rgba_upload_1080p",  0.15},
            {"composite_1080p_x4", 0.30},
            {"composite_4k_x4",    0.35},
        });

    // ---- 场景判定（需求值 = 实时帧率 × 1.3 运行余量）--------------------------
    const auto findTest = [&](const char* id) -> const bench::TestResult* {
        for (const auto& t : report.cpu_tests)
            if (t.id == id) return &t;
        for (const auto& t : report.gpu_tests)
            if (t.id == id) return &t;
        return nullptr;
    };
    auto addScenario = [&](const char* id, const char* name, const char* basis_id,
                           double demand) {
        const auto* t = findTest(basis_id);
        if (!t || !t->ok || t->fps <= 0.0) return;  // 缺项/失败/跳过 → 不进表
        bench::Scenario s;
        s.id = id;
        s.name = name;
        s.basis = t;
        s.demand_fps = demand;
        report.scenarios.push_back(s);
    };
    // 单路视频（基础部署）
    addScenario("S1a", "单路 1080p30 HAP 视频",  "hap_decode_1080p",      39.0);
    addScenario("S1b", "单路 1080p60 HAP 视频",  "hap_decode_1080p",      78.0);
    addScenario("S2a", "单路 4K30 HAP 视频",     "hap_decode_4k",         39.0);
    addScenario("S2b", "单路 4K60 HAP 视频",     "hap_decode_4k",         78.0);
    // 多路编排（中型/大型）
    addScenario("S3a", "4 路并发 1080p30 HAP",   "hap_decode_1080p_par4", 156.0);
    if (findTest("hap_decode_1080p_par8") &&
        findTest("hap_decode_1080p_par8")->ok &&
        findTest("hap_decode_1080p_par8")->fps > 0)
        addScenario("S3b", "8 路并发 1080p30 HAP", "hap_decode_1080p_par8", 312.0);
    // GPU 合成能力
    addScenario("S4a", "1080p 画布 4 层合成 60fps", "composite_1080p_x4", 78.0);
    addScenario("S4b", "4K 画布 4 层合成 60fps",    "composite_4k_x4",    78.0);
    // 无硬解机器的软解回退
    addScenario("S5",  "软解回退 1080p30（转换链）",  "sws_1080p",         39.0);
    // 真实素材档（--fap；需求 = 素材帧率 × 1.3。参数轴=码流 Mbps（I/O
    // 侧直接量纲）——分辨率只是码流的间接描述符，选型按码流对表）
    if (report.fap_mode && report.fap_fps > 0.0) {
        char nm[96];
        std::snprintf(nm, sizeof(nm), "real bitstream %.0f Mbps realtime x1",
                      report.fap_mbps);
        addScenario("SF1", nm, "fap_decode_serial", report.fap_fps * 1.3);
        std::snprintf(nm, sizeof(nm), "real bitstream %.0f Mbps x4 concurrent",
                      report.fap_mbps * 4.0);
        addScenario("SF2", nm, "fap_decode_par4", report.fap_fps * 1.3 * 4.0);
        // 稳定性判定不进能力/需求比值表（比值语义不适用于最坏帧指标），
        // 由测试表"帧稳定性"行的最坏帧评分直接呈现
    }

    // ---- 报告 ------------------------------------------------------------------
    bench::printReport(report);

    // JSON 落盘（默认 exe 同目录；重定向场景用户可显式指定路径）
    std::filesystem::path out = json_path;
    if (out.empty()) {
        char exe_buf[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, exe_buf, MAX_PATH);
        out = std::filesystem::path(exe_buf).parent_path() / "bench_result.json";
    }
    {
        std::FILE* f = nullptr;
        if (fopen_s(&f, out.string().c_str(), "wb") == 0 && f) {
            const std::string json = bench::toJson(report);
            std::fwrite(json.data(), 1, json.size(), f);
            std::fclose(f);
            std::printf("JSON result: %s\n", out.string().c_str());
        } else {
            std::fprintf(stderr, "warning: JSON write failed (%s)\n",
                         out.string().c_str());
        }
    }

    const char grade = report.grade();
    std::printf("exit code: %d\n", grade == 'C' ? 1 : 0);

    // ---- 双击运行保持窗口（任意键退出）----------------------------------------
    // 控制台子系统 exe 被 Explorer 双击启动时，系统为其新建控制台且只有
    // 本进程挂在该控制台上——main 返回后窗口立即关闭，报告来不及看。
    // 判据 GetConsoleProcessList()==1：独占控制台 = 双击启动 → 等按键；
    // 从 cmd/终端/脚本启动时列表含父 shell（≥2）→ 不暂停，管道与自动化
    // 调用不受影响。
#ifdef _WIN32
    {
        DWORD console_procs[16] = {};
        const DWORD n = GetConsoleProcessList(console_procs, 16);
        if (n == 1) {
            std::printf("\nPress any key to exit...\n");
            (void)_getch();
        }
    }
#endif
    return grade == 'C' ? 1 : 0;
}
