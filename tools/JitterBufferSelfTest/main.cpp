// ============================================================================
//  JitterBuffer / MediaAxis 自测（独立控制台程序，无框架依赖）
//
//  编译（MSVC，MediaCore 头路径）：
//    cl /nologo /std:c++20 /EHsc /O2 ^
//       /I"D:\19_NodeEditorCPP\NodeEditorCPP\src\Common\MediaCore" ^
//       main.cpp /Fe:jbs_test.exe
//  运行：jbs_test.exe（全过输出 ALL PASSED，退出码 0）
//
//  覆盖（对应 2026-12-05 打戳三路重构的设计承诺）：
//    T1 轴消抖：±6ms 到达抖动 → 输出 pts 间隔恒定（抖动不进轴）
//    T2 丢帧恢复：间隔 ≈ 3×period → 相位伺服平滑收敛（跳格已废弃）
//    T3 帧率切换：60→30fps 中位数窗重收敛 + 护栏不失控
//    T4 无漂移：100s 仿真轴与"到达+offset"偏差有界（<±250ms 窗）
//    T5 释放门：帧不早于 pts−lead 放行，到期即放
//    T6 溢出护栏：积压 >64 帧丢最老保最新
// ============================================================================

#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <vector>

#include "live/JitterBuffer.hpp"

using ms::LiveFrame;
using ms::LiveFramePtr;
using ms::MediaAxis;
using ms::JitterBuffer;

static int g_fail = 0;
#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (!(cond)) {                                                     \
            std::printf("FAIL: %s (line %d)\n", msg, __LINE__);            \
            ++g_fail;                                                      \
        }                                                                  \
    } while (0)

static LiveFramePtr mkFrame(std::int64_t pts) {
    auto f = std::make_shared<LiveFrame>();
    f->w = 4; f->h = 4; f->rgba.assign(4 * 4 * 4, 0);
    f->pts_us = pts;
    return f;
}

// 合成到达序列：60fps 基准 + 均匀相位抖动（±jitter_us，伪随机）
static std::vector<std::int64_t> arrivals60(int n, std::int64_t jitter_us) {
    std::vector<std::int64_t> v;
    v.reserve(n);
    std::int64_t t = 1'000'000;
    for (int i = 0; i < n; ++i) {
        const int ph = (i * 2654435761u) % 1000; // 确定性伪随机相位
        v.push_back(t + (ph % 2 ? jitter_us : -jitter_us) * (ph % 7) / 7);
        t += 16'667;
    }
    return v;
}

// T1：±6ms 抖动 → 输出间隔偏离 16667 应 < 2ms（伺服残差），且远小于输入抖动
static void t1_dejitter() {
    MediaAxis ax;
    ax.reset(120'000);
    auto arr = arrivals60(600, 6'000);
    std::int64_t last = -1, max_dev = 0;
    int warm = 0;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const std::int64_t pts = ax.stamp(arr[i]);
        if (last > 0) {
            const std::int64_t iv = pts - last;
            if (++warm > 30) { // 预热（中位数窗填满）
                const std::int64_t dev = iv - 16'667 > 0
                                             ? iv - 16'667 : 16'667 - iv;
                if (dev > max_dev) max_dev = dev;
            }
        }
        last = pts;
    }
    CHECK(max_dev < 2'000, "T1 输出间隔偏差 <2ms（输入抖动 ±6ms）");
}

// T2：第 100 帧处丢 2 帧（到达间隔 ≈ 3×period）→ 相位伺服平滑收敛：
//     无大间隔尖峰（跳格已废——与抖动耦合会误踢轴），且 150 帧内
//     相位误差回到 <5ms（1/16 指数收敛）
static void t2_loss_recovery() {
    MediaAxis ax;
    ax.reset(120'000);
    std::int64_t t = 1'000'000;
    std::int64_t last = -1, max_iv = 0, max_dev = 0;
    for (int i = 0; i < 300; ++i) {
        const std::int64_t pts = ax.stamp(t);
        if (last > 0) {
            const std::int64_t iv = pts - last;
            if (iv > max_iv) max_iv = iv;
        }
        last = pts;
        if (i > 150) { // 丢帧（i=99）后 50 帧：伺服应已收敛
            std::int64_t dev = pts - (t + 120'000);
            if (dev < 0) dev = -dev;
            if (dev > max_dev) max_dev = dev;
        }
        t += (i == 99 ? 50'000 : 16'667);
    }
    CHECK(max_iv < 25'000, "T2 无间隔尖峰（伺服平滑收敛）");
    CHECK(max_dev < 5'000, "T2 相位误差 150 帧内收敛 <5ms");
}

// T3：60→30fps 切换 → 30 帧内输出间隔收敛到 33333±3ms
static void t3_fps_switch() {
    MediaAxis ax;
    ax.reset(120'000);
    std::int64_t t = 1'000'000;
    std::int64_t last = -1;
    std::int64_t max_dev_after = 0;
    int n_after = 0;
    for (int i = 0; i < 300; ++i) {
        const std::int64_t pts = ax.stamp(t);
        if (last > 0 && i > 130) { // 切换后 30 帧
            const std::int64_t iv = pts - last;
            const std::int64_t dev =
                iv - 33'333 > 0 ? iv - 33'333 : 33'333 - iv;
            if (dev > max_dev_after) max_dev_after = dev;
            ++n_after;
        }
        last = pts;
        t += (i < 100 ? 16'667 : 33'333);
    }
    CHECK(n_after > 100 && max_dev_after < 3'000,
          "T3 帧率切换后间隔收敛 33333±3ms");
}

// T4：100s 仿真（6000 帧，含 ±6ms 抖动 + 周期性丢帧）轴不漂移：
//     |pts − (arrival + offset)| 恒 < 250ms（重锚窗内）
static void t4_no_drift() {
    MediaAxis ax;
    const std::int64_t off = 120'000;
    ax.reset(off);
    auto arr = arrivals60(6000, 6'000);
    std::int64_t max_dev = 0;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        if (i % 997 == 0) continue; // 模拟随机丢帧（相位伺服追赶）
        const std::int64_t pts = ax.stamp(arr[i]);
        std::int64_t dev = pts - (arr[i] + off);
        if (dev < 0) dev = -dev;
        if (dev > max_dev) max_dev = dev;
    }
    CHECK(max_dev < 250'000, "T4 100s 仿真轴偏差 <±250ms（无漂移失控）");
}

// T5：释放门——帧 pts = 到达 + 100ms，lead 50ms：
//     now < pts−50 不放行；now ≥ pts−50 即放；顺序保持
static void t5_release_gate() {
    std::vector<LiveFramePtr> out;
    JitterBuffer jb([&](const LiveFramePtr& f) { out.push_back(f); }, 50'000);
    // t=0：推 3 帧，pts = 0/16667/33333 + 100000
    for (int i = 0; i < 3; ++i) jb.push(mkFrame(i * 16'667 + 100'000));
    jb.pump(49'999);   // pts−lead = 50/66/83ms 均未到期
    CHECK(out.empty(), "T5 未到期不放行");
    jb.pump(120'000);  // pts−lead = 50/66/83ms 全到期
    CHECK(out.size() == 3, "T5 到期全放行");
    CHECK(out[0]->pts_us < out[1]->pts_us && out[1]->pts_us < out[2]->pts_us,
          "T5 放行序 = pts 序");
    jb.pump(200'000);  // 空转无害
    CHECK(out.size() == 3, "T5 空转不放行");
}

// T6：溢出护栏——不 pump 连推 70 帧 → 队列封顶 64、丢 6、最老被丢
static void t6_overflow() {
    std::vector<LiveFramePtr> out;
    JitterBuffer jb([&](const LiveFramePtr& f) { out.push_back(f); }, 50'000);
    for (int i = 0; i < 70; ++i) jb.push(mkFrame(1'000'000 + i * 16'667));
    CHECK(jb.queued() == 64, "T6 队列封顶 64");
    CHECK(jb.dropped() == 6, "T6 溢出丢 6");
    jb.pump(10'000'000); // 全到期 → 放行 64 帧
    CHECK(out.size() == 64, "T6 放行数 = 封顶容量");
}

int main() {
    t1_dejitter();
    t2_loss_recovery();
    t3_fps_switch();
    t4_no_drift();
    t5_release_gate();
    t6_overflow();
    if (g_fail == 0) std::printf("ALL PASSED\n");
    else             std::printf("%d FAILURES\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
