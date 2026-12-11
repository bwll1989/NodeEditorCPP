// ============================================================================
//  NetworkIngest 实现 —— avformat 收流 → 解码 → RGBA → 打戳上抛
// ============================================================================

#include "live/NetworkIngest.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
}

#include "clock/ClockProvider.hpp"

#include "live/LanProbe.hpp" // join 接口探测（localaddr 钉定，与发送端同构）

namespace ms {

bool NetworkIngest::onStart() {
    avformat_network_init(); // 进程内幂等（FFmpeg 网络层全局一次）
    // 【M1 2026-11-27 降级】udp 组播分诊取证（2026-11-26）曾临时开
    // AV_LOG_DEBUG——DEBUG 级连 socket syscall 细节一起放行，进程级
    // 污染所有 FFmpeg 模块（解码/swscale 海量刷屏）。回落 INFO：open
    // 失败时 av_log(ERROR) 明细仍可见（分诊足够）；需 syscall 级取证
    // 时临时改回 DEBUG。
    av_log_set_level(AV_LOG_INFO);
    return true;
}

// ---------------------------------------------------------------------------
// recvLoop：打开 → 读包解码 → RGBA 打戳上抛；异常/断流 → 重开（自愈）
// ---------------------------------------------------------------------------
void NetworkIngest::recvLoop() {
    AVFormatContext* fmt = nullptr;
    const AVCodec*   dec_desc = nullptr;
    AVCodecContext*  dec = nullptr;
    SwsContext*      sws = nullptr;
    int              vs_index = -1;
    std::int64_t     last_log_ms = 0;
    // 【2026-12-05 阶段② TS-PTS 媒体轴】锚点状态（函数局部，跨重开循环
    // 存活；重开连接成功时强制重锚——见"已连接"处与打戳点）
    bool          ts_anchored  = false;
    std::int64_t  ts_anchor_us = 0; ///< 锚帧 TS PTS（µs，流时基换算）
    std::int64_t  al_anchor_us = 0; ///< 锚帧对齐钟到达时刻（µs）
    std::int64_t  last_ts_us   = 0; ///< 上一帧 TS PTS（µs——跳变检测基准）
    std::int64_t  last_out_pts = 0; ///< 单调护栏（0=尚未打戳）
    std::uint64_t ts_reanchors = 0; ///< 锚定/重锚计数（含首帧锚定，稳态=1）
    int sws_w = 0, sws_h = 0;          // sws 转换器当前目标尺寸（变化重建判据）
    enum AVPixelFormat sws_fmt = AV_PIX_FMT_NONE; // 源像素格式（同上）

    auto closeAll = [&]() {
        if (dec != nullptr) avcodec_free_context(&dec);
        if (fmt != nullptr) avformat_close_input(&fmt);
        if (sws != nullptr) { sws_freeContext(sws); sws = nullptr; }
        dec_desc = nullptr;
        vs_index = -1;
        sws_w = 0; sws_h = 0; sws_fmt = AV_PIX_FMT_NONE;
        connected_.store(false, std::memory_order_release);
    };

    while (running_.load(std::memory_order_acquire)) {
        // ---- 打开（低延迟选项组）----
        // 【2026-11-23 双网卡免疫】join 接口钉定：多网卡机器 FFmpeg 默认
        // join 可能落在 loopback/虚拟网卡 = 永远收不到物理网组播——与发
        // 送端同构。裁决/日志统一在 appendLanLocaladdr（URL 显式 > 进程
        // 显式配置 > 自动探测；探测规则见 LanProbe.hpp）。
        const std::string open_url =
            appendLanLocaladdr(source_ref_, "mcast:ingest");
        AVDictionary* opts = nullptr;
        av_dict_set(&opts, "fflags", "nobuffer", 0);
        av_dict_set(&opts, "probesize", "32768", 0);
        av_dict_set(&opts, "analyzeduration", "0", 0);
        av_dict_set(&opts, "buffer_size", "4194304", 0);   // 4M UDP 收缓冲
                                                           // （组播突发削峰）
        av_dict_set(&opts, "timeout", "3000000", 0);        // 3s 断流检测
        av_dict_set(&opts, "reuse", "1", 0);                // 组播端口复用
        // 【2026-11-26 分诊隔离】Live 组播源恒 MPEG-TS（MpegTsSender 出
        // 流）——显式指定格式跳过探测层：EIO 若出在探测层（读首包）会转
        // 移到 find_stream_info 的"流信息探测失败"分支，与 socket 层失败
        // （getaddrinfo/bind/join）彻底区分 + 省首包等待。
        const AVInputFormat* ifmt = av_find_input_format("mpegts");
        const int ret = avformat_open_input(&fmt, open_url.c_str(),
                                            ifmt, &opts);
        av_dict_free(&opts);
        if (ret < 0) {
            // 【2026-11-26 错误码取证】"打开失败"笼统日志无法分诊——udp
            // 组播 open 内含 bind/join + 格式探测读首包：ETIMEDOUT=探测
            // 收不到包（组播被滤/发送端未推流/AP 不转发组播）；
            // EADDRNOTAVAIL=localaddr join 失败（IP 不在本机接口）。
            char errbuf[AV_ERROR_MAX_STRING_SIZE] = {0};
            av_strerror(ret, errbuf, sizeof(errbuf));
            // 分诊提示（2026-11-26 实锤：udp 读持续 EAGAIN 超过 rw_timeout
            // 时 FFmpeg retry_transfer_wrapper 返回 AVERROR(EIO)——"I/O
            // error" 与 ETIMEDOUT 同义 = 收不到包，socket/join 均成功（设
            // 备日志零 FFmpeg 错误行可证）。发送端三静默态：编辑器未运行/
            // 源无帧未发包/组播被滤）
            const char* hint = "";
            if (ret == AVERROR(ETIMEDOUT) || ret == AVERROR(EIO))
                hint = "（收不到首包：编辑器未运行/源未出帧未发包/组播被滤/AP 不转发）";
            else if (ret == AVERROR(EADDRNOTAVAIL))
                hint = "（localaddr 非本机接口，join 失败）";
            logThrottled("打开失败（2s 重试）[" + std::string(errbuf) +
                             "]" + hint + " " + open_url,
                         last_log_ms, 2000);
            closeAll();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }

        // ---- 选流 + 建解码器 ----
        if (avformat_find_stream_info(fmt, nullptr) < 0) {
            logThrottled("流信息探测失败（重开）", last_log_ms, 2000);
            closeAll();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        vs_index = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1,
                                       &dec_desc, 0);
        if (vs_index < 0 || dec_desc == nullptr) {
            logThrottled("无视频流（重开）", last_log_ms, 2000);
            closeAll();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        dec = avcodec_alloc_context3(dec_desc);
        if (dec == nullptr || avcodec_parameters_to_context(
                                  dec, fmt->streams[vs_index]->codecpar) < 0) {
            closeAll();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        dec->flags |= AV_CODEC_FLAG_LOW_DELAY; // B帧0 流：低延迟直出
        // 【2026-11-23 2 线程】原单线程（1.5 核@1080p60）是"零帧级延迟"
        // 刻意决策——但 display 端帧同步排程 target_latency 默认 120ms
        // （≥7 帧），frame threading 引入的 1 帧流水缓冲（thread_count-1）
        // 完全被排程窗吸收。2 线程软解省约半核（1080p60 单线程 h264 是
        // display 端 CPU 大头），延迟语义不变。
        dec->thread_count = 2;
        if (avcodec_open2(dec, dec_desc, nullptr) < 0) {
            logThrottled("解码器打开失败（重开）", last_log_ms, 2000);
            closeAll();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            continue;
        }
        std::fprintf(stderr, "net: connected %s (%s %dx%d)\n",
                     open_url.c_str(), dec_desc->name,
                     dec->width, dec->height);
        std::fflush(stderr);
        ts_anchored = false; // 新流会话强制重锚（发送端重装配后 PTS 归零）

        // ---- 读包解码循环 ----
        AVPacket* pkt = av_packet_alloc();
        AVFrame*  fr = av_frame_alloc();
        bool stream_ok = true;
        while (stream_ok && running_.load(std::memory_order_acquire)) {
            const int r = av_read_frame(fmt, pkt);
            if (r < 0) { // 断流/超时 → 重开（自愈）
                logThrottled("流中断（重开）", last_log_ms, 2000);
                break;
            }
            if (pkt->stream_index != vs_index) { av_packet_unref(pkt); continue; }
            if (avcodec_send_packet(dec, pkt) < 0) { av_packet_unref(pkt); continue; }
            av_packet_unref(pkt);

            while (true) {
                const int rr = avcodec_receive_frame(dec, fr);
                if (rr == AVERROR(EAGAIN) || rr == AVERROR_EOF) break;
                if (rr < 0) { stream_ok = false; break; } // 解码异常 → 重开

                // 帧尺寸/格式变化 → sws 重建（组播源切分辨率/格式自愈）
                if (sws == nullptr || fr->width != sws_w ||
                    fr->height != sws_h ||
                    fr->format != sws_fmt) {
                    if (sws != nullptr) sws_freeContext(sws);
                    sws = sws_getContext(fr->width, fr->height,
                                         static_cast<AVPixelFormat>(fr->format),
                                         fr->width, fr->height,
                                         AV_PIX_FMT_RGBA,
                                         SWS_BILINEAR, nullptr, nullptr, nullptr);
                    sws_w = fr->width;
                    sws_h = fr->height;
                    sws_fmt = static_cast<AVPixelFormat>(fr->format);
                    if (sws == nullptr) { stream_ok = false; break; }
                }

                auto out = newFrame(); // 池化（rgba 缓冲复用，消逐帧 8MB 分配）
                out->w = fr->width;
                out->h = fr->height;
                out->rgba.resize(static_cast<std::size_t>(fr->width) *
                                 fr->height * 4);
                const uint8_t* src[4] = {fr->data[0], fr->data[1],
                                         fr->data[2], fr->data[3]};
                const int stride[4] = {fr->linesize[0], fr->linesize[1],
                                       fr->linesize[2], fr->linesize[3]};
                uint8_t* dst[1] = {out->rgba.data()};
                const int dst_stride[1] = {fr->width * 4};
                sws_scale(sws, src, stride, 0, fr->height, dst,
                          const_cast<int*>(dst_stride));

                // 【2026-12-05 阶段② TS-PTS 媒体钟打戳】应显时刻 = 锚定
                // 对齐钟 + TS PTS 相对差 + 延迟预算。TS PTS 由编辑端
                // MpegTsSender 自编辑端媒体钟线性映射（首帧锚定），帧间
                // 隔精确——到达/解码抖动不再烙进 pts（旧"解码出画时刻+
                // 预算"把段 B 网络抖动直接写进时间轴，display 排程被抖
                // 成一顿一顿）。锚点取到达时刻：整体传输延迟只平移轴、
                // 恒定预算语义不变，抖动只在锚点生效一次、不逐帧累积；
                // 组播同流同达 → 多 display 锚点差亚毫秒 + 同一 PTS 差
                // → 跨机帧同步语义保持（对齐钟含 SNTP offset）。
                std::int64_t out_pts = 0;
                if (fr->pts != AV_NOPTS_VALUE) {
                    // 解码帧 pts 与包同时间基（pkt_timebase 未设时即流
                    // 时基，TS 恒 1/90000）
                    const AVRational tb = dec->pkt_timebase.num > 0
                        ? dec->pkt_timebase
                        : fmt->streams[vs_index]->time_base;
                    const std::int64_t ts_us =
                        av_rescale_q(fr->pts, tb,
                                     AVRational{1, 1000000});
                    // 不连续检测【相邻帧差】：流重启（PTS 归零→大负
                    // 跳）/ 换源（跳变超 ±2s）。不可用相对锚累计差——
                    // 那会随流线性增长，每 2s 误触发一次重锚（冒烟测
                    // 试 idx=60/120/180/240 实锤，2026-12-05）
                    const std::int64_t jump = ts_us - last_ts_us;
                    if (!ts_anchored) {
                        ts_anchor_us = ts_us;
                        al_anchor_us = processAlignedNowUs();
                        ts_anchored  = true;
                        ++ts_reanchors;
                        last_out_pts = 0;
                    } else if (jump < -2'000'000 || jump > 2'000'000) {
                        // 优先轴【连续平移】：锚沿旧轴外推到新 PTS——
                        // display 排程零跳变；仅外推会回跳（时间回退，
                        // 真断点/回绕）才整轴跳到 now。ts 基更新两种
                        // 分支一致（外推式已含平移量）。
                        const std::int64_t al_new =
                            al_anchor_us + (ts_us - ts_anchor_us);
                        ts_anchor_us = ts_us;
                        ++ts_reanchors;
                        if (al_new + schedule_delay_us_ > last_out_pts) {
                            al_anchor_us = al_new; // 连续：pts 不跳
                        } else {
                            al_anchor_us = processAlignedNowUs();
                            last_out_pts = 0;      // 回跳：跳 now 重起
                        }
                    }
                    last_ts_us = ts_us;
                    out_pts = al_anchor_us + (ts_us - ts_anchor_us);
                    if (out_pts <= last_out_pts) // 单调护栏（B 帧 0 流
                        out_pts = last_out_pts + 1; // 理论单调，防御）
                    last_out_pts = out_pts;
                } else {
                    // 无 PTS 包兜底：退回旧行为（到达+预算——仅该帧抖动
                    // 入轴；正常 TS 流不出现）
                    out_pts = processAlignedNowUs();
                }
                out->pts_us = out_pts + schedule_delay_us_;

                // 【2026-11-25 帧率取证】收端实际解码交付帧率（5s 一条，
                // 与 NdiIngest 同款）——组播链路瓶颈段定位：editor 端采集/
                // 组播正常而本行低 = 网络段（带宽/组播 join）瓶颈。
                {
                    using namespace std::chrono;
                    const std::int64_t now_ms = duration_cast<milliseconds>(
                        steady_clock::now().time_since_epoch()).count();
                    static thread_local std::int64_t  s_last_ms = 0;
                    static thread_local std::uint64_t s_last_n  = 0;
                    if (s_last_ms == 0) {
                        s_last_ms = now_ms;
                        s_last_n =
                            frames_received_.load(std::memory_order_relaxed);
                    } else if (now_ms - s_last_ms >= 5000) {
                        const std::uint64_t n =
                            frames_received_.load(std::memory_order_relaxed);
                        std::fprintf(stderr,
                                     "live-ingest: recv rate %.1f fps"
                                     "(recv %llu drop %llu re-anchor %llu) %dx%d\n",
                                     double(n - s_last_n) /
                                         double(now_ms - s_last_ms) * 1000.0,
                                     static_cast<unsigned long long>(n),
                                     static_cast<unsigned long long>(
                                         frames_dropped_.load(
                                             std::memory_order_relaxed)),
                                     static_cast<unsigned long long>(
                                         ts_reanchors),
                                     out->w, out->h);
                        std::fflush(stderr);
                        s_last_ms = now_ms;
                        s_last_n  = n;
                    }
                }
                connected_.store(true, std::memory_order_release);
                presentFrame(std::move(out));
            }
        }
        av_packet_free(&pkt);
        av_frame_free(&fr);
        closeAll();
        if (running_.load(std::memory_order_acquire))
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}

} // namespace ms
