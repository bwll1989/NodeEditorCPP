// ============================================================================
//  BenchReport.hpp —— MergePlayerBench 评分/报告框架（header-only）
// ----------------------------------------------------------------------------
//  定位（2026-12-03 硬件选型需求）：display 端播放链路性能基准测试的
//  数据模型 + 评分规则 + 双输出（控制台文本 / JSON）。
//
//  评分语义（统一公式，全表适用）：
//      score = clamp( 实测值 / 达标需求 × 60, 0, 100 )
//    * 60 分  = 恰好满足实时播放需求（需求值已含运行余量系数）
//    * 100 分 = 实测达需求值 1.67×（≈66% 以上余量，健康部署水位）
//    * 超出封顶 100（分数衡量"够不够"，不奖励无意义堆料）
//
//  场景判定（硬件选型直接依据）：display 端典型负载档位，每档给出
//  PASS/FAIL + 余量百分比，部署前在目标机跑一遍即知该机可承载的规模。
// ============================================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace bench {

// ---------------------------------------------------------------------------
// FrameStability —— 帧生成稳定性（多路同步核心指标：逐帧耗时分布）
// ---------------------------------------------------------------------------
// 多路同步播放对"平均吞吐"不敏感，对"最坏帧"极敏感：任一路任一帧超出
// 帧预算，该路即表现为卡顿/失步（平均再高也救不回）。口径：
//   * budget_ms   帧预算 = 1000/实时目标 fps（未含余量的硬实时线）
//   * p50/p95/p99/max 逐帧耗时分布（max = 失步直接判据）
//   * jitter_ms   帧时标准差（抖动幅度）
//   * over_pct    超预算帧占比；max_run 最大连续超预算帧数（连续卡顿长度）
// ---------------------------------------------------------------------------
struct FrameStability {
    bool   has       = false;
    double budget_ms = 0;
    double avg_ms    = 0;
    double p50_ms    = 0;
    double p95_ms    = 0;
    double p99_ms    = 0;
    double max_ms    = 0;    ///< 最坏帧耗时（失步直接判据）
    double jitter_ms = 0;    ///< 帧时标准差（抖动）
    double over_pct  = 0;    ///< 超预算帧占比 %
    int    max_run   = 0;    ///< 最大连续超预算帧数（0 = 无超时）
    std::int64_t frames = 0;
};

/// 由逐帧耗时样本计算稳定性分布（CPU/GPU 测试单元共用）
inline FrameStability stabilityFromSamples(std::vector<double>& ms,
                                           double budget_ms) {
    FrameStability st;
    st.has       = true;
    st.budget_ms = budget_ms;
    st.frames    = static_cast<std::int64_t>(ms.size());
    if (ms.empty()) return st;
    double sum = 0.0;
    for (double v : ms) sum += v;
    st.avg_ms = sum / static_cast<double>(ms.size());
    double var = 0.0;
    for (double v : ms) var += (v - st.avg_ms) * (v - st.avg_ms);
    st.jitter_ms = std::sqrt(var / static_cast<double>(ms.size()));
    std::vector<double> sorted(ms);
    std::sort(sorted.begin(), sorted.end());
    const auto pct = [&](double p) {
        const std::size_t i = static_cast<std::size_t>(
            p * static_cast<double>(sorted.size() - 1) + 0.5);
        return sorted[(std::min)(i, sorted.size() - 1)];
    };
    st.p50_ms = pct(0.50);
    st.p95_ms = pct(0.95);
    st.p99_ms = pct(0.99);
    st.max_ms = sorted.back();
    int over = 0, run = 0;
    for (double v : ms) {
        if (v > budget_ms) {
            ++over;
            ++run;
            if (run > st.max_run) st.max_run = run;
        } else {
            run = 0;
        }
    }
    st.over_pct = 100.0 * static_cast<double>(over) /
                  static_cast<double>(ms.size());
    return st;
}

// ---------------------------------------------------------------------------
// TestResult —— 单项测试结果
//   指标约定：视频帧类测试以 fps 为主指标；带宽类（memcpy/上传）以 GB/s
//   为主指标。score 按 main 指标映射，两者都写入结果供 JSON 消费。
// ---------------------------------------------------------------------------
struct TestResult {
    std::string id;            ///< 测试项 id（JSON 键，英文稳定标识）
    std::string name;          ///< 中文名（控制台/报告展示）
    double      fps      = 0;  ///< 帧率（帧类测试；0 = 不适用）
    double      ms_frame = 0;  ///< 单帧耗时 ms
    double      gbps     = 0;  ///< 吞吐 GB/s（带宽类测试；0 = 不适用）
    /// 码流双轴（解码类测试的直接 sizing 参数）：
    ///   mbps     = 压缩比特流消费速率（磁盘读/网络/传输侧需求量纲）
    ///   dxt_mbps = 解压后 DXT 产出速率（CPU 解码工作量/GPU 上传量纲）
    /// 注意：HAP5 解码耗时与码流大小非线性（形态决定 Snappy 路径），
    /// 码流轴直接对应 I/O 侧，解码侧看 dxt 轴 + 实测 ms/帧
    double      mbps     = 0;
    double      dxt_mbps = 0;
    FrameStability stability;  ///< 帧生成稳定性（逐帧分布；has=false 未测）
    double      score    = 0;  ///< 0-100（60 = 实时及格线）
    std::string note;          ///< 备注（跳过原因/附加信息）
    bool        ok       = true; ///< false = 测试执行失败（score 记 0）

    /// 按需求值评分：demand = 实时播放需求 fps（已含余量系数）。
    /// （std::min 加括号——防调用点 windows.h 的 min 宏污染）
    void scoreByFps(double demand_fps) {
        score = (demand_fps > 0.0)
                    ? (std::min)(100.0, (fps / demand_fps) * 60.0)
                    : 0.0;
    }
    /// 按需求带宽评分：demand = 需求 GB/s
    void scoreByGbps(double demand_gbps) {
        score = (demand_gbps > 0.0)
                    ? (std::min)(100.0, (gbps / demand_gbps) * 60.0)
                    : 0.0;
    }
    /// 按最坏帧评分（稳定性项专用）：budget = 帧预算（1000/实时目标 fps，
    /// 未含余量的硬实时线）。60 分 = 最坏帧恰好压线；100 = ≤ 预算/1.67
    void scoreByWorstMs(double worst_ms, double budget_ms) {
        score = (worst_ms > 0.0)
                    ? (std::min)(100.0, budget_ms / worst_ms * 60.0)
                    : 0.0;
    }
};

// ---------------------------------------------------------------------------
// Scenario —— 硬件选型场景判定行
// ---------------------------------------------------------------------------
struct Scenario {
    std::string id;              ///< 场景 id
    std::string name;            ///< 负载描述（"4 路 1080p30 HAP 视频"）
    double      demand_fps = 0;  ///< 判定需求（帧率需求 × 1.3 运行余量）
    const TestResult* basis = nullptr; ///< 依据的测试项
    double      headroom() const {  ///< 余量百分比（负数 = 不达标）
        return (basis && basis->fps > 0.0 && demand_fps > 0.0)
                   ? (basis->fps / demand_fps - 1.0) * 100.0
                   : -100.0;
    }
    double ratio() const {  ///< 实测/需求 倍数（能力÷需求的直观读数）
        return (basis && basis->fps > 0.0 && demand_fps > 0.0)
                   ? basis->fps / demand_fps
                   : 0.0;
    }
    bool pass() const { return headroom() >= 0.0; }
};

// ---------------------------------------------------------------------------
// Report —— 全量结果（CPU 测试表 + GPU 测试表 + 场景表 + 主机信息）
// ---------------------------------------------------------------------------
struct Report {
    std::string cpu_name;        ///< CPU 型号
    int         cpu_cores = 0;   ///< 逻辑核数
    std::string gpu_name;        ///< GL_RENDERER 字符串
    std::string gl_version;      ///< GL 版本串
    std::string gpu_vendor;      ///< GL vendor
    bool        gl_ok = false;   ///< GL 上下文是否可用（false = GPU 组跳过）

    /// 真实素材模式（--fap <file>）：解码项基于真实 .fap 比特流——
    /// 真实 Snappy 码流结构是最保守的解码工作量口径（合成载荷两种
    /// 快路径都偏快），选型判定以此模式结果为权威
    bool        fap_mode = false;
    std::string fap_info;      ///< "1920x1080@30 123帧 345.2MB"
    double      fap_fps  = 0;  ///< 素材帧率（真实素材场景需求基准）
    double      fap_mbps = 0;  ///< 素材平均码流 Mbps（I/O 侧直接量纲）

    std::vector<TestResult> cpu_tests;
    std::vector<TestResult> gpu_tests;
    std::vector<Scenario>   scenarios;

    /// CPU/GPU 加权总分（ok=false 项按 0 计入——失败即拉低，不静默跳过）
    /// 权重表见 BenchMain 的 kCpuWeights/kGpuWeights（与输出注释同源）。
    double cpu_score = 0;
    double gpu_score = 0;

    /// 结论级别：A = 全场景通过；B = 基础场景（单路）通过；C = 基础不过
    char grade() const {
        bool basic = false, all = true;
        for (const auto& s : scenarios) {
            if (!s.pass()) all = false;
            if (s.id.rfind("S1", 0) == 0 && s.pass()) basic = true; // 基础组
        }
        // S1 场景组缺失（GPU 不可用等异常）也按 C 处理——宁严勿松
        bool has_basic = false;
        for (const auto& s : scenarios)
            if (s.id.rfind("S1", 0) == 0) has_basic = true;
        if (all && has_basic) return 'A';
        if (basic) return 'B';
        return 'C';
    }
};

// ---------------------------------------------------------------------------
// 加权总分：按 id 取各测试项得分加权平均（权重和归一——缺项测试自动
// 让权重重分配，机器不支持的项目不影响总分；ok=false 的失败项按 0 分
// 计入——失败即拉低，不静默豁免）
// ---------------------------------------------------------------------------
template <typename Weights>
double weightedScore(const std::vector<TestResult>& tests,
                     const Weights& weights) {
    double sum = 0.0, wsum = 0.0;
    for (const auto& [id, w] : weights) {
        for (const auto& t : tests) {
            if (t.id == id) {
                sum += t.score * w;
                wsum += w;
                break;
            }
        }
    }
    return wsum > 0.0 ? sum / wsum : 0.0;
}

// ---------------------------------------------------------------------------
// 控制台输出（UTF-8；ConsoleUtf8 已由 main 初始化）
// ---------------------------------------------------------------------------
inline void printReport(const Report& r) {
    std::printf("\n================ MergePlayerBench Hardware Assessment Report ================\n");
    std::printf("CPU: %s (%d logical cores)\n", r.cpu_name.c_str(), r.cpu_cores);
    if (r.gl_ok)
        std::printf("GPU: %s\nGL : %s（%s）\n",
                    r.gpu_name.c_str(), r.gl_version.c_str(),
                    r.gpu_vendor.c_str());
    else
        std::printf("GPU: unavailable (GL context creation failed -- GPU suite skipped)\n");
    if (r.fap_mode)
        std::printf("Asset: real .fap %s (decode entries measured on real bitstream)\n",
                    r.fap_info.c_str());

    std::printf("\n---- CPU suite (score 60=realtime pass, 100=1.67x headroom) ----\n");
    for (const auto& t : r.cpu_tests) {
        if (!t.ok) {
            std::printf("  %-26s FAILED  %s\n", t.name.c_str(), t.note.c_str());
            continue;
        }
        char line[256];
        if (t.fps > 0) {
            if (t.mbps > 0.0)
                std::snprintf(line, sizeof(line),
                              "%7.1f fps %5.2f ms/frame bitrate %5.0f/DXT %5.0f Mb",
                              t.fps, t.ms_frame, t.mbps, t.dxt_mbps);
            else
                std::snprintf(line, sizeof(line), "%7.1f fps  %6.2f ms/frame",
                              t.fps, t.ms_frame);
        } else
            std::snprintf(line, sizeof(line), "%7.2f GB/s            ",
                          t.gbps);
        std::printf("  %-26s %s  score %5.1f\n", t.name.c_str(), line, t.score);
        if (t.stability.has)
            std::printf(
                "      stability: p50=%.2f p95=%.2f p99=%.2f max=%.2f ms "
                "(budget %.1f) jitter %.2f over-budget %.2f%% max-consecutive %d frames\n",
                t.stability.p50_ms, t.stability.p95_ms, t.stability.p99_ms,
                t.stability.max_ms, t.stability.budget_ms,
                t.stability.jitter_ms, t.stability.over_pct,
                t.stability.max_run);
    }

    if (r.gl_ok) {
        std::printf("\n---- GPU suite (same as above) ----\n");
        for (const auto& t : r.gpu_tests) {
            if (!t.ok) {
                std::printf("  %-26s FAILED  %s\n", t.name.c_str(),
                            t.note.c_str());
                continue;
            }
            char line[256];
            if (t.fps > 0)
                std::snprintf(line, sizeof(line), "%7.1f fps  %6.2f ms/frame",
                              t.fps, t.ms_frame);
            else
                std::snprintf(line, sizeof(line), "%7.2f GB/s",
                              t.gbps);
            std::printf("  %-26s %s  score %5.1f\n", t.name.c_str(), line,
                        t.score);
            if (t.stability.has)
                std::printf(
                    "      stability: p50=%.2f p95=%.2f p99=%.2f max=%.2f ms "
                    "(budget %.1f) jitter %.2f over-budget %.2f%% max-consecutive %d frames\n",
                    t.stability.p50_ms, t.stability.p95_ms,
                    t.stability.p99_ms, t.stability.max_ms,
                    t.stability.budget_ms, t.stability.jitter_ms,
                    t.stability.over_pct, t.stability.max_run);
        }
    }

    std::printf("\n---- Hardware sizing scenarios (requirement includes 30%% runtime headroom) ----\n");
    for (const auto& s : r.scenarios) {
        std::printf("  %-28s %s  capability/requirement = %5.2fx\n", s.name.c_str(),
                    s.pass() ? "[ PASS ]" : "[ FAIL ]",
                    s.ratio());
    }

    std::printf("\nOverall score:  CPU %5.1f   GPU %5.1f\n", r.cpu_score,
                r.gpu_score);
    const char* grade_desc =
        r.grade() == 'A' ? "A —— 满足全部评估场景，硬件富余"
        : r.grade() == 'B' ? "B —— 满足单路基础播放，多路场景需降配"
                           : "C —— 基础播放不达标，建议升级硬件";
    std::printf("Overall grade:  %s\n", grade_desc);
    std::printf("===============================================================\n");
}

// ---------------------------------------------------------------------------
// JSON 输出（手写序列化——bench 目标不引 Poco，保持部署零负担；
// 字符串统一 JSON 转义，中文按 UTF-8 字节原样透传）
// ---------------------------------------------------------------------------
inline void jsonEscape(const std::string& in, std::string& out) {
    for (char c : in) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04X", c);
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
}

inline std::string jsonStr(const std::string& s) {
    std::string out = "\"";
    jsonEscape(s, out);
    out += "\"";
    return out;
}

inline std::string toJson(const Report& r) {
    std::string j = "{\n";
    j += "  \"tool\": " + jsonStr("MergePlayerBench") + ",\n";
    j += "  \"version\": " + jsonStr("1.1.0") + ",\n";
    j += "  \"cpu_score\": " + std::to_string(r.cpu_score) + ",\n";
    j += "  \"gpu_score\": " + std::to_string(r.gpu_score) + ",\n";
    j += "  \"grade\": " + jsonStr(std::string(1, r.grade())) + ",\n";
    j += "  \"real_asset\": {\"used\": " + std::string(r.fap_mode ? "true" : "false") +
         ", \"info\": " + jsonStr(r.fap_info) +
         ", \"fps\": " + std::to_string(r.fap_fps) +
         ", \"avg_mbps\": " + std::to_string(r.fap_mbps) + "},\n";
    j += "  \"host\": {"
         " \"cpu\": " + jsonStr(r.cpu_name) +
         ", \"logical_cores\": " + std::to_string(r.cpu_cores) +
         ", \"gpu\": " + jsonStr(r.gpu_name) +
         ", \"gl_version\": " + jsonStr(r.gl_version) +
         ", \"gl_vendor\": " + jsonStr(r.gpu_vendor) +
         ", \"gl_ok\": " + (r.gl_ok ? "true" : "false") + "},\n";

    auto tests_json = [](const std::vector<TestResult>& ts,
                         const char* key) {
        std::string s = std::string("  \"") + key + "\": [\n";
        for (size_t i = 0; i < ts.size(); ++i) {
            const auto& t = ts[i];
            s += "    {\"id\": " + jsonStr(t.id) +
                 ", \"name\": " + jsonStr(t.name) +
                 ", \"fps\": " + std::to_string(t.fps) +
                 ", \"ms_per_frame\": " + std::to_string(t.ms_frame) +
                 ", \"gbps\": " + std::to_string(t.gbps) +
                 ", \"mbps\": " + std::to_string(t.mbps) +
                 ", \"dxt_mbps\": " + std::to_string(t.dxt_mbps);
            if (t.stability.has)
                s += ", \"stability\": {\"budget_ms\": " +
                     std::to_string(t.stability.budget_ms) +
                     ", \"p50_ms\": " + std::to_string(t.stability.p50_ms) +
                     ", \"p95_ms\": " + std::to_string(t.stability.p95_ms) +
                     ", \"p99_ms\": " + std::to_string(t.stability.p99_ms) +
                     ", \"max_ms\": " + std::to_string(t.stability.max_ms) +
                     ", \"jitter_ms\": " + std::to_string(t.stability.jitter_ms) +
                     ", \"over_budget_pct\": " + std::to_string(t.stability.over_pct) +
                     ", \"max_over_run\": " + std::to_string(t.stability.max_run) +
                     ", \"frames\": " + std::to_string(t.stability.frames) + "}";
            s += ", \"score\": " + std::to_string(t.score) +
                 ", \"ok\": " + (t.ok ? "true" : "false") +
                 ", \"note\": " + jsonStr(t.note) + "}";
            if (i + 1 < ts.size()) s += ",";
            s += "\n";
        }
        s += "  ],\n";
        return s;
    };
    j += tests_json(r.cpu_tests, "cpu_tests");
    j += tests_json(r.gpu_tests, "gpu_tests");

    j += "  \"scenarios\": [\n";
    for (size_t i = 0; i < r.scenarios.size(); ++i) {
        const auto& s = r.scenarios[i];
        j += "    {\"id\": " + jsonStr(s.id) +
             ", \"name\": " + jsonStr(s.name) +
             ", \"demand_fps\": " + std::to_string(s.demand_fps) +
             ", \"measured_fps\": " +
             std::to_string(s.basis ? s.basis->fps : 0.0) +
             ", \"pass\": " + (s.pass() ? "true" : "false") +
             ", \"headroom_pct\": " + std::to_string(s.headroom()) + "}";
        if (i + 1 < r.scenarios.size()) j += ",";
        j += "\n";
    }
    j += "  ]\n}\n";
    return j;
}

} // namespace bench
