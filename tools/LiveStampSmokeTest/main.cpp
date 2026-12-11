// ============================================================================
//  LiveStampSmokeTest —— 阶段② TS-PTS 媒体钟打戳 端到端冒烟测试
//
//  场景：lavfi testsrc2(320x240@30fps) → x264/mpeg4 → MPEG-TS →
//        udp://127.0.0.1（loopback 单播）→ ms::NetworkIngest 收流打戳。
//  注入【最恶劣段 B 抖动】：发送侧每 5 帧一组突发写出 + 167ms 静默
//  （到达间隔 max ≈167ms，而帧周期仅 33ms——旧"到达+预算"打戳会产出
//  ~0ms 聚簇 + ~167ms 空洞；新 TS-PTS 打戳 pts 间隔应恒 ≈33.3ms）。
//
//  判据（排除前 10 帧预热）：
//    P1 收帧 ≥ 150
//    P2 pts 严格单调
//    P3 pts 间隔中位数 ∈ [30, 37]ms（≈33333µs 帧周期）
//    P4 pts 间隔 min > 15ms（无聚簇——旧打戳会 ≈0ms）
//    P5 pts 间隔 max < 100ms（无空洞——旧打戳会 ≈167ms）
//  到达间隔统计仅打印对照（证明突发确实注入了到达侧）。
//
//  编译（cl，输出到 build/bin 以便就地加载 MediaCore.dll + FFmpeg dll）：
//    cl /nologo /std:c++20 /EHsc /O2 /utf-8 ^
//       /I src\Common\MediaCore /I 3rdParty\ffmpeg-8.1.1-full_build-shared\include ^
//       main.cpp ^
//       /Fe:..\..\build\bin\livestamp_smoke.exe ^
//       /link ..\..\build\bin\MediaCore.lib ^
//       ..\..\3rdParty\ffmpeg-8.1.1-full_build-shared\lib\avformat.lib ^
//       ..\..\3rdParty\ffmpeg-8.1.1-full_build-shared\lib\avcodec.lib ^
//       ..\..\3rdParty\ffmpeg-8.1.1-full_build-shared\lib\avutil.lib ^
//       ..\..\3rdParty\ffmpeg-8.1.1-full_build-shared\lib\swscale.lib ^
//       ..\..\3rdParty\ffmpeg-8.1.1-full_build-shared\lib\avfilter.lib
//  运行：livestamp_smoke.exe（ALL PASSED 退出码 0；约 15s）
// ============================================================================

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
}

#include "live/NetworkIngest.hpp" // MediaCore.dll 导出（阶段②被测对象）

using ms::LiveFramePtr;

namespace {

int  g_fail = 0;
#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (cond) std::printf("PASS: %s\n", msg);                          \
        else {                                                             \
            std::printf("FAIL: %s\n", msg);                                \
            ++g_fail;                                                      \
        }                                                                  \
    } while (0)

struct Rec {
    std::int64_t arrival_us; // 收帧时刻（steady，µs）
    std::int64_t pts_us;     // ingest 打出的应显时刻
};

std::mutex           g_mtx;
std::vector<Rec>     g_recs;

void onFrame(const LiveFramePtr& f) {
    const auto now = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    std::lock_guard<std::mutex> lk(g_mtx);
    g_recs.push_back({now, f->pts_us});
}

// ---------------------------------------------------------------------------
// 发送端：lavfi 源 → 编码 → mpegts/udp，突发节奏（5 帧一簇 + 167ms 静默）
// ---------------------------------------------------------------------------
bool runSender() {
    // lavfi demuxer 本构建不含——纯手工生成测试帧（移动渐变条纹），
    // 零外部依赖；测试只关心时间轴，内容无关紧要。
    const int w = 320, h = 240;

    SwsContext* sws = nullptr; // 源即 YUV420P，无需转换

    // 编码器候选：x264 → MF → mpeg4 兜底（测试只关心时间轴）
    AVCodecContext* enc = nullptr;
    const AVCodec*  enc_desc = nullptr;
    for (const char* name : {"libx264", "h264_mf", "mpeg4"}) {
        enc_desc = avcodec_find_encoder_by_name(name);
        if (enc_desc == nullptr) continue;
        enc = avcodec_alloc_context3(enc_desc);
        enc->width  = w;
        enc->height = h;
        enc->time_base = AVRational{1, 90000}; // TS 标准时基（与 MpegTsSender 同）
        enc->framerate = AVRational{30, 1};
        enc->pix_fmt = AV_PIX_FMT_YUV420P;
        enc->gop_size = 30;
        enc->max_b_frames = 0;                 // 解码序=显示序
        enc->bit_rate = 2'000'000;
        if (std::strcmp(name, "libx264") == 0)
            av_opt_set(enc->priv_data, "tune", "zerolatency", 0); // 无 lookahead——与 MpegTsSender 同
        if (avcodec_open2(enc, enc_desc, nullptr) >= 0) {
            std::fprintf(stderr, "sender: encoder %s\n", name);
            break;
        }
        avcodec_free_context(&enc);
        enc = nullptr;
    }
    if (enc == nullptr) { std::fprintf(stderr, "sender: no encoder\n"); return false; }

    AVFormatContext* mux = nullptr;
    if (avformat_alloc_output_context2(&mux, nullptr, "mpegts",
                                       "udp://127.0.0.1:52001?pkt_size=1316") < 0)
        return false;
    AVStream* vs = avformat_new_stream(mux, nullptr);
    avcodec_parameters_from_context(vs->codecpar, enc);
    vs->time_base = enc->time_base;
    AVDictionary* mo = nullptr;
    av_dict_set(&mo, "muxrate", "0", 0);
    av_dict_set(&mo, "flush_packets", "1", 0);
    if (avio_open(&mux->pb, mux->url, AVIO_FLAG_WRITE) < 0 ||
        avformat_write_header(mux, &mo) < 0) {
        std::fprintf(stderr, "sender: udp/mux open failed\n");
        return false;
    }
    av_dict_free(&mo);

    AVPacket* pkt = av_packet_alloc();
    AVFrame*  yuv = av_frame_alloc();
    yuv->format = AV_PIX_FMT_YUV420P;
    yuv->width  = w;
    yuv->height = h;
    av_frame_get_buffer(yuv, 0);

    const int      kTotal = 330; // 66 突发组 ≈ 11s 内容时间

    for (int i = 0; i < kTotal; ++i) {
        // 突发节奏：每 5 帧一簇，簇间静默 ≈ 5×33.3ms（内容时间对齐，
        // 防止 TS PTS 与 wall clock 持续漂移干扰延迟稳定性观察）
        if (i > 0 && i % 5 == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(167));
        // 生成测试帧：横向移动渐变条纹（Y 逐帧滚动，U/V 中性灰）
        const int off = (i * 8) % 256;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                yuv->data[0][y * yuv->linesize[0] + x] =
                    static_cast<uint8_t>((x + y + off) & 0xFF);
        if (yuv->data[1] != nullptr) {
            std::memset(yuv->data[1], 128,
                        static_cast<std::size_t>(yuv->linesize[1]) * ((h + 1) / 2));
            std::memset(yuv->data[2], 128,
                        static_cast<std::size_t>(yuv->linesize[2]) * ((h + 1) / 2));
        }
        yuv->pts = static_cast<std::int64_t>(i) * 3003; // 90kHz/30fps，精确媒体钟
        if (avcodec_send_frame(enc, yuv) < 0) break;
        while (avcodec_receive_packet(enc, pkt) == 0) {
            av_packet_rescale_ts(pkt, enc->time_base, vs->time_base);
            pkt->stream_index = vs->index;
            av_interleaved_write_frame(mux, pkt);
            av_packet_unref(pkt);
        }
    }
    avcodec_send_frame(enc, nullptr); // flush 尾包
    while (avcodec_receive_packet(enc, pkt) == 0) {
        av_packet_rescale_ts(pkt, enc->time_base, vs->time_base);
        pkt->stream_index = vs->index;
        av_interleaved_write_frame(mux, pkt);
        av_packet_unref(pkt);
    }
    av_write_trailer(mux);

    av_packet_free(&pkt);
    av_frame_free(&yuv);
    avcodec_free_context(&enc);
    avio_closep(&mux->pb);
    avformat_free_context(mux);
    std::fprintf(stderr, "sender: sent %d frames\n", kTotal);
    return true;
}

std::int64_t median(std::vector<std::int64_t> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v[v.size() / 2];
}

} // namespace

int main() {
    // 收端（被测对象）：schedule_delay 50ms；URL 带 localaddr=127.0.0.1
    // 跳过网卡探测（LanProbe 裁决链"URL 显式指定"分支）
    ms::NetworkIngest ingest("udp://127.0.0.1:52001?localaddr=127.0.0.1",
                             0, 50'000, onFrame);
    if (!ingest.start()) {
        std::fprintf(stderr, "ingest start failed\n");
        return 1;
    }

    if (!runSender()) {
        ingest.stop();
        return 1;
    }
    std::this_thread::sleep_for(std::chrono::seconds(2)); // 排空在途帧
    ingest.stop();

    std::vector<Rec> recs;
    { std::lock_guard<std::mutex> lk(g_mtx); recs = std::move(g_recs); }
    std::printf("\nframes received %zu (ingest count %llu)\n", recs.size(),
                static_cast<unsigned long long>(ingest.framesReceived()));

    if (recs.size() < 20) {
        std::printf("FAIL: too few frames received (stamping chain broken)\n");
        return 1;
    }

    // 预热剔除（连接建立 + 解码器启动 + 首簇节奏相位）
    const std::size_t skip = std::min<std::size_t>(10, recs.size() - 2);
    std::vector<std::int64_t> pts_d, arr_d;
    bool mono = true;
    for (std::size_t i = skip + 1; i < recs.size(); ++i) {
        const std::int64_t dp = recs[i].pts_us - recs[i - 1].pts_us;
        const std::int64_t da = recs[i].arrival_us - recs[i - 1].arrival_us;
        if (dp <= 0) mono = false;
        pts_d.push_back(dp);
        arr_d.push_back(da);
    }
    const std::int64_t med = median(pts_d);
    const std::int64_t pmin = *std::min_element(pts_d.begin(), pts_d.end());
    const std::int64_t pmax = *std::max_element(pts_d.begin(), pts_d.end());
    const std::int64_t amax = *std::max_element(arr_d.begin(), arr_d.end());
    const std::int64_t amin = *std::min_element(arr_d.begin(), arr_d.end());

    // 诊断：>50ms 的 pts 间隔定位（索引、pts 间隔、对应到达间隔）
    for (std::size_t k = 0; k < pts_d.size(); ++k) {
        if (pts_d[k] > 50'000)
            std::printf("  [diag] idx=%zu ptsDelta=%.1fms arrDelta=%.1fms\n",
                        skip + 1 + k, pts_d[k] / 1000.0,
                        arr_d[k] / 1000.0);
    }

    std::printf("pts interval: median %.1fms min %.1fms max %.1fms\n",
                med / 1000.0, pmin / 1000.0, pmax / 1000.0);
    std::printf("arrival interval (reference): min %.1fms max %.1fms (167ms burst injected)\n",
                amin / 1000.0, amax / 1000.0);

    CHECK(recs.size() >= 150, "P1 收帧量 ≥ 150");
    CHECK(mono,               "P2 pts 严格单调");
    CHECK(med >= 30'000 && med <= 37'000,
              "P3 pts 间隔中位数 ≈ 33.3ms（媒体钟节拍）");
    CHECK(pmin > 15'000,      "P4 无聚簇（min > 15ms）");
    CHECK(pmax < 100'000,     "P5 无空洞（max < 100ms；旧到达打戳 ≈167ms）");

    std::printf("\n%s（fail=%d）\n", g_fail == 0 ? "ALL PASSED" : "FAILED",
                g_fail);
    return g_fail == 0 ? 0 : 1;
}
