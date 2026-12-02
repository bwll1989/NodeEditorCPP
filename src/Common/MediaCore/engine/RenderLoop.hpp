// ============================================================================
//  RenderLoop.hpp —— 渲染主循环编排（§5.2+§5.5+§5.6 的每帧组装，两端同源）
//
//  每帧编排（2026-11-18 整理：单线程版 renderFrame 无消费者退役，仅存
//  只读合成一个入口）：
//
//  ① composeFrame()——"解算→读已发布帧→绘制"只读合成（渲染线程模式）：
//      解码已剥离到 DecodeDriver 独立线程（自适应节拍 8ms/100ms + poke），
//      渲染线程只做映射（纯数学）+ find/frameView 读已发布帧 + 合成，
//      任何负载下不被解码阻塞。适用：Player 渲染线程（RenderThread）。
//      （历史上的 renderFrame() 一体化单线程版——produce 驱动解码 + 合成
//      同循环——已随"解码渲染分离"架构无消费者退役；需要单线程编排时
//      从 git 历史本文件找回。）
//
//  buildDrawList 纯函数为映射唯一事实源（同源原则，§2.1：预览和实际上屏
//  不一致的经典 bug 从根上杜绝——输入相同则绘制列表相同）。
//
//  Player 侧主循环现状（渲染线程 + 解码驱动线程双线程）：
//      RenderThread::loop（渲染线程）:
//          composeFrame(scene, player_id, ow, oh, 栅格时刻, scheduler, renderer);
//            ↑ GL 后端：backend_->endFrame()（SwapBuffers 呈现）在
//              composeFrame 返回后立即调用（2026-11-04 黑屏根因修复——
//              旧 platformPresent 独立步骤在双线程改造中丢失，见
//              RenderThread.cpp 呈现修复注释）
//          pacer.waitUntil(...);                        // present 相位对齐
//      DecodeDriver（驱动线程）:
//          循环 buildDrawList → 逐项 scheduler.produce（解码推进）
// ============================================================================

#pragma once

#include <cstddef>
#include <string>

#include "engine/MediaScheduler.hpp"
#include "engine/ScreenMapper.hpp"

namespace ms {

// ---------------------------------------------------------------------------
// FrameStats —— 单帧渲染统计（诊断日志/测试断言用）
// ---------------------------------------------------------------------------
struct FrameStats {
    std::size_t items    = 0; ///< 解算出的绘制项数
    std::size_t drawn    = 0; ///< 实际绘制（取得帧并写入）的项数
    std::size_t no_frame = 0; ///< 源未就绪/该时刻无帧而跳过的项数
    std::size_t invalid  = 0; ///< 素材缺失等非法项数
    // 【画面新鲜度 2026-11-30】本帧实际绘制帧的最大媒体滞后（us）：
    // max over drawn items of (di.media_us − fv.pts_us)。
    // 语义：>0 = 发布槽画面落后解算目标（解码吞吐不足/seek 补齐中），
    // 0 = 画面恰为目标帧；pts==0 的无时间轴源（Text/Live）豁免不参与
    // 统计（与上方未来帧拒绝同一豁免口径）。端间对比 = 显示内容同步差
    // 的直接度量（帧心跳 5s 打点带出，无门控）。
    std::int64_t max_lag_us = 0;
};

/// 只读合成一帧：解算 → 取【已发布帧】→ 绘制（不驱动解码）
///
/// 【渲染架构：解码与渲染线程分离】解码驱动是 DecodeDriver 线程的职责，
/// 本函数只经 find+frameView 读取解码线程已发布的最近帧——渲染线程在
/// 任何负载下都只做映射（纯数学）+ 读帧 + 合成，永不被解码阻塞；
/// 源未就绪的 clip 由上层按占位跳过（no_frame 计数），解码线程
/// 就绪后自动换真画面。
///
/// \return 本帧统计（no_frame = 源未就绪或无已发布帧）
template <typename RendererT>
FrameStats composeFrame(const Scene& scene,
                        const std::string& player_id,
                        int out_w, int out_h,
                        std::int64_t session_time_us,
                        MediaScheduler& scheduler,
                        RendererT& renderer,
                        FitMode mode = FitMode::Stretch) {
    FrameStats stats;

    // ---- 0. 帧开始：清屏 ----
    // 【瞬卡探针 2026-11-05】beginFrame 耗时（GL 后端含窗口就绪化/清屏）——
    // 丢帧归因第三层：compose 慢时分清"beginFrame / 解算 / draw"。
    // MS_CANVAS_DBG 门控 + 500ms 节流（>8ms 才打）。
    const auto t_begin0 = std::chrono::steady_clock::now();
    renderer.beginFrame(out_w, out_h);
    {
        const auto begin_us = std::chrono::duration_cast<
            std::chrono::microseconds>(std::chrono::steady_clock::now() -
                                       t_begin0)
                                  .count();
        static const bool s_dbg = std::getenv("MS_CANVAS_DBG") != nullptr;
        if (s_dbg && begin_us > 8'000) {
            static std::int64_t s_last_log_ms = 0;
            const std::int64_t now_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count();
            if (now_ms - s_last_log_ms > 500) {
                s_last_log_ms = now_ms;
                std::fprintf(stderr,
                             "compose-probe: beginFrame %lldus（>8ms）\n",
                             static_cast<long long>(begin_us));
                std::fflush(stderr);
            }
        }
    }

    // ---- 1. 解算：活跃 clip（z 序）× 画布映射 → 本机绘制项 ----
    // 与解码驱动线程同一 buildDrawList 纯函数（两端同源；映射结果
    // 各自调用互不影响——输入相同则绘制列表相同）
    const std::vector<DrawItem> items =
        buildDrawList(scene, player_id, out_w, out_h, session_time_us, mode);
    stats.items = items.size();

    // ---- 2. 逐项取【已发布帧】并绘制（不解码——零阻塞）----
    // 【瞬卡探针】逐项 draw 耗时（GL 后端含 interop map/D2D/unmap + 着色
    // 器绘制）——>8ms 打点（500ms 节流）：渲染丢帧的合成层细分布点。
    // 探针关闭时时间戳全部省略（热路径零 now() 调用）。
    static const bool s_probe = std::getenv("MS_CANVAS_DBG") != nullptr;
    for (const DrawItem& di : items) {
        if (di.asset == nullptr || di.clip == nullptr) { ++stats.invalid; continue; }

        // 只读查表（读锁 <1µs；shared_ptr 保活）+ 读原子发布槽（acquire，无锁）
        // 【帧号寻址 2026-11-30】frameViewAt(media_us) = 按解算目标时刻
        // 选帧（"pts ≤ 目标 的最大 pts 已发布帧"），替代旧行为"画发布槽
        // 最新帧"。旧行为的画面内容时刻由解码能力决定（解码慢 1 帧 = 端间
        // 画面内容差 1 帧）；选帧语义下解码超前时（预取库存）渲染恒选到
        // 精确目标帧 → 帧内容时刻只由时间轴决定，端间差收敛到时钟差。
        // 基类默认回退 frameView()：Text/Live/图片等源行为零变化。
        const auto t_find0 = s_probe ? std::chrono::steady_clock::now()
                                     : std::chrono::steady_clock::time_point{};
        auto src = scheduler.find(di.asset->id);
        FrameView fv;
        const bool got = src != nullptr && src->frameViewAt(di.media_us, fv) &&
                         fv.valid();
        const auto t_find1 = s_probe ? std::chrono::steady_clock::now() : t_find0;
        if (!got) {
            ++stats.no_frame; // 槽空/无 pts≤目标 的帧：占位跳过（自愈）
            continue;
        }

        // ---- 【未来帧拒绝 2026-11-17】保留兜底 --------------------------------
        // frameViewAt 选帧已保证 pts ≤ media_us（视频源）；此拒绝对走基类
        // 回退（frameView 最新帧）的源仍然必要：发布帧 pts 超前渲染目标
        // 100ms 以上 = 解码目标发生过回退（STOP 归零/seek 回退/重锚倒回）
        // 而解码线程尚未发布回退后的目标帧——画出来就是"停止后长时间显示
        // 最后一帧"。拒绝本帧绘制（露出背景），解码线程发布目标时刻帧后
        // 自动恢复。
        // 【为何安全】正常前向播放发布帧恒滞后/等于目标（produce 补齐语义
        // 只发布目标帧，pts ≤ media_us）；EOF 末帧停留（pts 滞后目标）不受
        // 影响；慢解码追赶同向滞后；Text/Live 静态帧 pts 恒 0 天然豁免；
        // 容差 100ms 覆盖帧跨度+驱动拍间隔（8ms）的正常抖动。
        if (fv.pts_us > di.media_us + 100'000) {
            ++stats.no_frame; // 未来帧：拒绝（跳回过渡期，目标帧未解出）
            continue;
        }

        if (renderer.draw(di, fv)) {
            ++stats.drawn;
            // 【画面新鲜度 2026-11-30】本帧绘制帧相对解算目标的媒体滞后
            // ——显示内容端间同步差的直接证据源（帧心跳 5s 带出）。
            // pts==0（Text/Live 无时间轴）豁免：media_us−0 会把 clip 内
            // 偏移误报成滞后，与未来帧拒绝的豁免口径一致。
            if (fv.pts_us > 0) {
                const std::int64_t lag = di.media_us - fv.pts_us;
                if (lag > stats.max_lag_us) stats.max_lag_us = lag;
            }
            // 【拍节奏探针 2026-12-01】每拍打印选中的素材帧 pts——
            // run-length 分析"每素材帧显示拍数"的无伪影通道（capture
            // 导帧会把渲染拍拖慢到 40Hz，BMP 序列测的是节流后节奏）。
            // MS_RHYTHM_DBG=1 独立门控（与 MS_CANVAS_DBG 解耦，其余探针
            // 关闭时也能跑节奏量化）；仅视频源（pts>0）。
            if (fv.pts_us > 0) [[unlikely]] {
                static const bool s_rhythm =
                    std::getenv("MS_RHYTHM_DBG") != nullptr;
                if (s_rhythm)
                    std::fprintf(stderr, "[rhythm] media=%lld pts=%lld\n",
                                 static_cast<long long>(di.media_us),
                                 static_cast<long long>(fv.pts_us));
            }
        }
        else                       ++stats.invalid;
        const auto draw_us = s_probe
                                 ? std::chrono::duration_cast<
                                       std::chrono::microseconds>(
                                       std::chrono::steady_clock::now() -
                                       t_find1)
                                       .count()
                                 : 0;
        const auto find_us = s_probe
                                 ? std::chrono::duration_cast<
                                       std::chrono::microseconds>(t_find1 -
                                                                  t_find0)
                                       .count()
                                 : 0;
        if (s_probe && (draw_us > 8'000 || find_us > 8'000)) {
            static std::int64_t s_last_log_ms = 0;
            const std::int64_t now_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count();
            if (now_ms - s_last_log_ms > 500) {
                s_last_log_ms = now_ms;
                std::fprintf(stderr,
                             "compose-probe: draw %lldus find %lldus"
                             "（>8ms 项内慢）\n",
                             static_cast<long long>(draw_us),
                             static_cast<long long>(find_us));
                std::fflush(stderr);
            }
        }
    }
    return stats;
}

} // namespace ms
