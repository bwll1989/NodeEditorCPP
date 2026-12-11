// ============================================================================
//  MpegTsSender 实现 —— Feed 轮询 → NVENC/x264 → MPEG-TS → UDP 组播
// ============================================================================

#include "live/MpegTsSender.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include "live/LanProbe.hpp" // 出口接口探测（localaddr 钉定）

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
}

namespace ms {

// ---------------------------------------------------------------------------
// FFmpeg 句柄集合（转发线程独占——本 struct 生命周期 = 编码会话）
// ---------------------------------------------------------------------------
struct MpegTsSender::Av {
    const AVCodec*             codec   = nullptr;
    AVCodecContext*            enc     = nullptr;
    AVStream*                  vs      = nullptr;
    AVFormatContext*           mux     = nullptr;
    SwsContext*                sws     = nullptr;
    AVFrame*                   yuv     = nullptr; ///< 编码输入帧（YUV420P）
    AVFrame*                   in      = nullptr; ///< RGBA 直喂包装帧（nvenc 专用）
    AVPacket*                  pkt     = nullptr; ///< 编码输出包（会话内复用）
    std::int64_t               pts     = 0;       ///< 递增 PTS（编码时基）
    std::int64_t               pace_rate_bps = 0; ///< pacing 速率（字节/s，0=未启用）
    std::int64_t               pace_tokens   = 0; ///< 桶内令牌（字节）
    std::int64_t               pace_last_us  = 0; ///< 上次补桶时刻
    bool                       nvenc_rgba = false; ///< true = RGBA 直喂（跳过 sws）
    /// 【2026-12-07 全屏 CUDA 死亡自愈】true = 本会话 send_frame 编码失败
    ///（区别于 write_frame 网络失败）——CUDA context 死亡（全屏显示模式
    /// 变化致 D3D 设备移除）或编码器内部状态损坏；runInner 据此累计
    /// nvenc 失败连击，连续 2 次即本会话降级 libx264
    bool                       enc_fatal  = false;
    std::int64_t               last_idr_us = 0; ///< 上次强制 IDR 时刻（us）
};

// ---------------------------------------------------------------------------
// 组播 URL 确定性分配
// ---------------------------------------------------------------------------
std::string multicastUrlFor(const std::string& asset_id) {
    // FNV-1a 32（与 MediaScheduler::Fnv1a64 同族——此处 32 位足够选址）
    std::uint32_t h = 2166136261u;
    for (unsigned char c : asset_id) {
        h ^= c;
        h *= 16777619u;
    }
    const unsigned o3 = 1 + ((h >> 8) & 0xFE);  // 1..255 奇数（合法主机位）
    const unsigned o4 = 1 + ((h >> 16) & 0xFE);
    const unsigned port = 50000 + (h % 10000);  // 50000..59999
    char buf[64];
    std::snprintf(buf, sizeof(buf),
                  "udp://239.100.%u.%u:%u?ttl=8&pkt_size=1316",
                  o3, o4, port);
    return buf;
}

// ---------------------------------------------------------------------------
// 网络层初始化（进程内一次；FFmpeg 8 需要显式调用）
// ---------------------------------------------------------------------------
namespace {
bool ffmpegNetInit() {
    static const bool ok = [] {
        avformat_network_init();
        return true;
    }();
    return ok;
}

/// 发包 pacing 桶容量（字节）：允许中等突发（帧内分包连续），超出部分
/// 按速率匀速出——消每帧整包突发（交换机缓冲溢出丢包根因）
constexpr std::int64_t kPaceBurstBytes = 16 * 1024;
} // namespace

MpegTsSender::MpegTsSender(std::string url, std::weak_ptr<LiveHub::Feed> feed,
                           std::string bind_ip)
    : url_(std::move(url)), feed_(std::move(feed)),
      bind_ip_(std::move(bind_ip)) {}

MpegTsSender::~MpegTsSender() { stop(); }

bool MpegTsSender::start() {
    if (running_.load(std::memory_order_acquire)) return true; // 幂等
    if (!ffmpegNetInit()) return false;
    running_.store(true, std::memory_order_release);
    try {
        worker_ = std::thread([this] { run(); });
    } catch (...) {
        running_.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

void MpegTsSender::stop() {
    // 【2026-12-07 根治】join 与 running_ 解耦（同 IngestBase::stop——
    // 析构 joinable thread = terminate = abort 的 WER 实锤防线）
    running_.store(false, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
    teardown();
}

// ---------------------------------------------------------------------------
// setupEncoder：编码器探测（NVENC → libx264）+ TS muxer 装配
// ---------------------------------------------------------------------------
bool MpegTsSender::setupEncoder(int w, int h) {
    // 尺寸对齐（H.264 编码器要求偶数；YUV420P 需 2 对齐）
    const int ew = (w / 2) * 2;
    const int eh = (h / 2) * 2;

    auto* a = new Av();
    av_.reset(a);
    av_ok_ = false; // 致命失败路径 teardown 时据此区分释放

    // ---- 码率：1080p60 ≈ 16Mbps 基准，按像素量/帧率缩放，clamp 4~40M ----
    const std::int64_t bitrate =
        std::clamp<std::int64_t>(
            static_cast<std::int64_t>(ew) * eh * 60 / (1920 * 1080) * 16'000'000 / 60,
            4'000'000, 40'000'000);

    // 发包 pacing 速率：编码码率 ×1.5（覆盖 TS 打包开销 188/184、PAT/PMT
    // 周期包与瞬时峰值），换算为字节/s
    a->pace_rate_bps = bitrate / 8 * 3 / 2;

    // ---- 编码器探测：nvenc 打开成功才用；否则回退 libx264 ----
    // 【2026-12-07 运行期降级】nvenc 会话运行中 CUDA context 死亡（全屏
    // 切换/显示器热插拔致 D3D 设备移除）→ 连续 2 次重建后仍编码失败 =
    // 驱动层不可恢复，本 sender 生命周期内直接跳过 nvenc 候选，x264 兜底
    // 保 display 出画（慢一点好过黑屏）。
    const char* candidates[] = {
        nvenc_banned_ ? "libx264" : "h264_nvenc", "libx264"};
    // 【2026-11-23 性能修复】nvenc 成功路径直接喂 RGBA（enc->pix_fmt=
    // AV_PIX_FMT_RGBA，内部 GPU 转换）——跳过 CPU sws RGBA→YUV420P
    //（1080p60 曾恒占约半核）。约束：源尺寸须无裁剪（奇数宽高被偶数
    // 对齐裁边时回退 yuv 路径走 sws）。色彩域显式 BT.601：与 display
    // 收端 sws 默认（SWS_CS_DEFAULT=601）闭环一致，颜色不漂移。
    const char* prev_name = nullptr; // banned 后两候选同名——跳过重复探测
    for (const char* name : candidates) {
        if (prev_name != nullptr && std::strcmp(name, prev_name) == 0) continue;
        prev_name = name;
        a->codec = avcodec_find_encoder_by_name(name);
        if (a->codec == nullptr) continue;
        a->enc = avcodec_alloc_context3(a->codec);
        if (a->enc == nullptr) continue;
        a->enc->width     = ew;
        a->enc->height    = eh;
        a->enc->time_base = AVRational{1, 90000}; // TS 标准时基
        a->enc->framerate = AVRational{30, 1};    // 元数据（实际按 Feed 帧驱动）
        a->enc->bit_rate  = bitrate;
        a->enc->gop_size  = 60;                   // 1s@60p / 2s@30p：新加入
                                                  // display 秒级出画
        a->enc->max_b_frames = 0;                 // 低延迟：解码序=显示序
        if (std::strcmp(name, "h264_nvenc") == 0) {
            // NVENC 低延迟 CBR：p1 最快 preset；无 B 帧已由 max_b_frames 保证
            av_opt_set(a->enc->priv_data, "preset", "p1", 0);
            av_opt_set(a->enc->priv_data, "rc", "cbr", 0);
            av_opt_set_int(a->enc->priv_data, "zerolatency", 1, 0);
            if (w == ew && h == eh) { // 无裁剪才可直喂（奇数宽高走 sws 裁剪）
                a->enc->pix_fmt     = AV_PIX_FMT_RGBA;
                a->enc->colorspace  = AVCOL_SPC_SMPTE170M; // BT.601（枚举名
                // SMPTE170M——与收端 sws 默认 SWS_CS_DEFAULT=601 闭环一致）
                a->enc->color_range = AVCOL_RANGE_MPEG; // limited（sws 同默认）
                a->nvenc_rgba       = true;
            } else {
                a->enc->pix_fmt = AV_PIX_FMT_YUV420P;
            }
        } else {
            a->enc->pix_fmt = AV_PIX_FMT_YUV420P;
            av_opt_set(a->enc->priv_data, "preset", "ultrafast", 0);
            av_opt_set(a->enc->priv_data, "tune", "zerolatency", 0);
            // 限 2 线程（sliced——zerolatency 禁 frame threading 无帧延迟）：
            // 默认线程数=核数会把 editor UI/渲染的 CPU 吃穿（用户报"很卡"
            // ——编码霸核拖累全进程）。2 线程 1080p ultrafast 编码能力
            // ≈50fps，不足帧率时 Feed 取 latest 跳帧，画面仍连续。
            av_opt_set(a->enc->priv_data, "threads", "2", 0);
        }
        const int open_ret = avcodec_open2(a->enc, a->codec, nullptr);
        if (open_ret >= 0) break;
        // 探测失败（无 N 卡/驱动会话超限等）：带原因日志——用户报"CPU 高"
        // 时可一眼确认是否静默降级到了 x264 软编（霸核大头）
        char errbuf[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(open_ret, errbuf, sizeof(errbuf));
        std::fprintf(stderr, "mcast: %s open failed (%s) -> trying next candidate\n",
                     name, errbuf);
        std::fflush(stderr);
        avcodec_free_context(&a->enc); // 探测失败（无 N 卡等）→ 下一候选
        a->enc  = nullptr;
        a->codec = nullptr;
    }
    if (a->enc == nullptr) {
        std::fprintf(stderr, "mcast: no usable H.264 encoder (both nvenc/x264 failed)\n");
        std::fflush(stderr);
        return false;
    }

    // ---- 编码输入帧 ----
    // RGBA 直喂（nvenc）：仅包装帧——data 指向 LiveFrame 像素（不持有），
    // send_frame 内部同步拷入 GPU pinned 缓冲后即可释放引用；LiveFrame
    // 帧内存恒不可变快照（新帧新对象永不复用），无悬垂窗口。
    // YUV 路径（x264 / 奇数裁剪回退）：自持 YUV420P 帧 + sws 转换。
    if (a->nvenc_rgba) {
        a->in = av_frame_alloc();
        if (a->in == nullptr) return false;
    } else {
        a->yuv = av_frame_alloc();
        a->yuv->format = AV_PIX_FMT_YUV420P;
        a->yuv->width  = ew;
        a->yuv->height = eh;
        if (av_frame_get_buffer(a->yuv, 0) < 0) return false;
        // ---- RGBA → YUV420P 转换器（sws 默认 BT.601——与收端闭环一致）----
        a->sws = sws_getContext(w, h, AV_PIX_FMT_RGBA,
                                ew, eh, AV_PIX_FMT_YUV420P,
                                SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (a->sws == nullptr) return false;
    }
    a->pkt = av_packet_alloc(); // 编码输出包（会话内复用——unref 复位语义）
    if (a->pkt == nullptr) return false;

    // ---- MPEG-TS muxer over UDP 组播 ----
    // 【2026-11-23 双网卡免疫】组播出口接口钉定：URL 保持场景存储的基础
    // 形式，发送前 append 本机 LAN IPv4（FFmpeg localaddr =
    // IP_MULTICAST_IF）。Windows 组播 best route 可能命中 127.0.0.1
    // （系统 224/4→loopback 默认路由 metric 最低）或 WSL 虚拟网卡 → 本机
    // 回环自收正常、局域网零包（探测规则见 LanProbe.hpp）。
    // 【2026-11-26 手动指定】裁决链（appendLanLocaladdr）：URL 显式
    // localaddr > 场景 bind_ip（live 属性下拉指定，随 pb 分发）>
    // 进程显式配置 > 自动探测。
    const std::string open_url =
        appendLanLocaladdr(url_, "mcast:sender", bind_ip_);
    if (avformat_alloc_output_context2(&a->mux, nullptr, "mpegts",
                                       open_url.c_str()) < 0)
        return false;
    a->vs = avformat_new_stream(a->mux, nullptr);
    if (a->vs == nullptr) return false;
    avcodec_parameters_from_context(a->vs->codecpar, a->enc);
    a->vs->time_base = a->enc->time_base;
    // TS 周期重传 SDT/PAT/PMT + 关键帧前头数据（新加入 display 快速出画）
    av_opt_set_int(a->mux->priv_data, "sdt_period",
                   static_cast<std::int64_t>(0.5 * AV_TIME_BASE), 0);
    av_opt_set_int(a->mux->priv_data, "pat_period",
                   static_cast<std::int64_t>(0.5 * AV_TIME_BASE), 0);
    if (!(a->mux->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&a->mux->pb, open_url.c_str(), AVIO_FLAG_WRITE) < 0) {
            std::fprintf(stderr, "mcast: multicast address open failed: %s\n",
                         open_url.c_str());
            std::fflush(stderr);
            return false;
        }
    }
    AVDictionary* opt = nullptr;
    av_dict_set(&opt, "muxrate", "0", 0); // VBR TS（按需打包——CBR mux 会
                                          // 填充空包翻倍带宽）
    av_dict_set(&opt, "flush_packets", "1", 0); // 每包即发（低延迟）
    const int ret = avformat_write_header(a->mux, &opt);
    av_dict_free(&opt);
    if (ret < 0) {
        std::fprintf(stderr, "mcast: TS header write failed: %s\n", url_.c_str());
        std::fflush(stderr);
        return false;
    }
    av_ok_ = true;
    enc_w_ = w; // 记录装配尺寸（runInner 帧尺寸变化检测用）
    enc_h_ = h;
    // 编码器名用 a->codec->name（探测成功即有效——启动诊断）
    std::fprintf(stderr, "mcast: multicast started %s (%s %dx%d %.1fMbps%s)\n",
                 open_url.c_str(), a->codec->name, ew, eh,
                 static_cast<double>(bitrate) / 1e6,
                 a->nvenc_rgba ? "，RGBA 直喂" : "");
    std::fflush(stderr);
    return true;
}

// ---------------------------------------------------------------------------
// encodeAndSend：RGBA 直喂（nvenc）/ RGBA→YUV420P→编码（x264），muxer 写出
// ---------------------------------------------------------------------------
bool MpegTsSender::encodeAndSend(const LiveFrame& frame) {
    Av* a = av_.get();

    // PTS = 发送端本地时钟（首帧锚定，此后恒单调递增）。
    // 【2026-12-07 混合驱动】收端 jitter buffer 以 PTS 差值排程——新帧
    // 全帧率/静止 30fps 保活两种节拍下 PTS 间隔均随实际发送节奏平滑，
    // 且不再读源时间戳（WGC 时间戳域跳变问题源头消除）。PTS 与收端
    // 排程的基准 = 首帧锚定，语义与此前一致仅常数偏移不同。
    if (first_pts_us_ == 0)
        first_pts_us_ = av_gettime();
    const std::int64_t stamp = av_gettime();
    // 【墙钟回拨/跳变收敛】PTS 基准是 av_gettime 墙钟（UTC 微秒）——
    // NTP 校时回拨或系统休眠唤醒后 stamp 可能回跳（负 delta，编码器
    // 拒收）或大幅前跳（帧全排到未来，display 长时间无画面）。锚随
    // 跳变收敛：输出 PTS 恒单调、间隔合理。
    std::int64_t delta_us = stamp - first_pts_us_;
    if (delta_us < last_delta_us_) { // 回拨：锚后移，PTS 延续上次值
        first_pts_us_ = stamp - last_delta_us_;
        delta_us      = last_delta_us_;
        std::fprintf(stderr, "mcast: PTS anchor backward-jump converged (wall clock jump/wake), schedule intact\n");
        std::fflush(stderr);
    } else if (delta_us - last_delta_us_ > 2'000'000) { // 前跳 >2s：锚前移
        first_pts_us_ = stamp - last_delta_us_ - 33333; // 推进 ≈1 帧间隔
        delta_us      = last_delta_us_ + 33333;
        std::fprintf(stderr,
                     "mcast: PTS 锚前跳收敛（墙钟前跳），排程不断\n");
        std::fflush(stderr);
    }
    if (delta_us == last_delta_us_) delta_us += 1; // 防重复 PTS（非单调拒收）
    last_delta_us_ = delta_us;
    a->pts = av_rescale_q(delta_us,
                          AVRational{1, 1000000}, a->enc->time_base);

    // 【2026-12-07 每秒强制 IDR】gop_size=60 按编码帧计数——PPT 静止期
    // WGC 零帧 → 1fps 保活 → IDR 间隔 60s；翻页大 I 帧组播突刺丢包后
    // display 解码冻结在旧画面，要等下一个 IDR 才能恢复（用户实测
    // "静止十几秒才有画面"吻合）。恒每 1s 强制 IDR：静止帧 IDR 增量
    // 极小，display 丢包恢复从最坏 60s → 1s。
    const std::int64_t now_idr = av_gettime();
    const bool force_idr = (now_idr - a->last_idr_us) >= 1'000'000;
    if (force_idr) a->last_idr_us = now_idr;

    if (a->nvenc_rgba) {
        // RGBA 直喂：包装帧指向源像素（send_frame 同步拷入 GPU——
        // LiveFrame 快照不可变，消费窗口内数据恒有效）
        a->in->format      = AV_PIX_FMT_RGBA;
        a->in->width       = frame.w;
        a->in->height      = frame.h;
        a->in->data[0]     = const_cast<std::uint8_t*>(frame.rgba.data());
        a->in->linesize[0] = frame.w * 4;
        a->in->pts         = a->pts;
        a->in->pict_type   = force_idr ? AV_PICTURE_TYPE_I
                                       : AV_PICTURE_TYPE_NONE;
        if (avcodec_send_frame(a->enc, a->in) < 0) {
            a->enc_fatal = true; // 编码侧死刑（网络无涉）——runInner 计数降级
            std::fprintf(stderr,
                         "mcast: %s send_frame failed（%s）\n",
                         a->codec->name,
                         a->nvenc_rgba ? "CUDA context dead (display mode change?)"
                                       : "编码器内部错误");
            std::fflush(stderr);
            return false;
        }
    } else {
        // RGBA → YUV420P（源 stride = w*4）
        const uint8_t* src_slice[1] = {frame.rgba.data()};
        const int      src_stride[1] = {frame.w * 4};
        sws_scale(a->sws, src_slice, src_stride, 0, frame.h,
                  a->yuv->data, a->yuv->linesize);
        a->yuv->pts = a->pts;
        a->yuv->pict_type = force_idr ? AV_PICTURE_TYPE_I
                                      : AV_PICTURE_TYPE_NONE;
        if (avcodec_send_frame(a->enc, a->yuv) < 0) {
            a->enc_fatal = true;
            std::fprintf(stderr, "mcast: %s send_frame failed\n", a->codec->name);
            std::fflush(stderr);
            return false;
        }
    }

    bool ok = true;
    while (avcodec_receive_packet(a->enc, a->pkt) == 0) {
        av_packet_rescale_ts(a->pkt, a->enc->time_base, a->vs->time_base);
        a->pkt->stream_index = a->vs->index;
        // 【2026-12-05 发包 pacing（token bucket）】按编码码率 ×1.5 匀速
        // 出包：旧逻辑每帧整包突发（一帧 ~33KB 瞬时入网），交换机缓冲
        // 溢出即组播丢包 → display 花屏/卡顿。桶容量 16KB 允许中等突发，
        // 赤字睡眠补足——发包节拍从"帧突发"变为近恒定速率，段 B 抖动
        // 源头直接减震（与收端 jitter ring 互不替代：一个治源头、一个
        // 治残余）。
        if (a->pace_rate_bps > 0) {
            const std::int64_t now = av_gettime();
            if (a->pace_last_us == 0) { // 首包起桶
                a->pace_last_us = now;
                a->pace_tokens  = kPaceBurstBytes;
            }
            a->pace_tokens += (now - a->pace_last_us) *
                              a->pace_rate_bps / 1'000'000;
            if (a->pace_tokens > kPaceBurstBytes)
                a->pace_tokens = kPaceBurstBytes;
            a->pace_last_us = now;
            a->pace_tokens -= a->pkt->size;
            if (a->pace_tokens < 0) { // 赤字 → 睡到补平（恒速出包）
                // 【2026-12-07 单帧等待 clamp 50ms】PPT 全屏翻页：4K 大
                // I 帧 ~500KB，按 3MB/s 速率赤字睡眠可达 167ms——编码
                // 线程被 pacing 拖死（后续帧排队丢帧），display 端卡顿。
                // clamp 后单帧最多睡 50ms，帧率下限 20fps，剩余赤字
                // 由桶复位平滑（突发交给 burst+网卡缓冲）。
                std::int64_t wait_us = -a->pace_tokens *
                    1'000'000 / a->pace_rate_bps;
                if (wait_us > 50'000) wait_us = 50'000;
                std::this_thread::sleep_for(
                    std::chrono::microseconds(wait_us));
                a->pace_tokens  = 0;
                a->pace_last_us = av_gettime();
            }
        }
        if (av_interleaved_write_frame(a->mux, a->pkt) < 0) ok = false;
        av_packet_unref(a->pkt);
    }
    av_packet_unref(a->pkt); // 收尾复位（下次 receive 前无脏状态）
    return ok;
}

// ---------------------------------------------------------------------------
// run：混合驱动转发——有新帧立即编码发送（NDI/Spout 全帧率），无新帧超
// 33ms 补发 latest（WGC 静止 30fps 保活）
// 【线程异常兜底壳 2026-12-07】任何漏接异常（分配/包装层）都不允许击穿
// std::thread——未捕获异常 = std::terminate = abort（WER 实锤 c0000409
// data=7，换源高频崩溃指纹吻合）。捕获后线程自退，stop 的 join 正常返回。
// ---------------------------------------------------------------------------
void MpegTsSender::run() {
    try {
        runInner();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "mcast: forward thread exited with exception: %s\n", e.what());
        std::fflush(stderr);
    } catch (...) {
        std::fprintf(stderr, "mcast: forward thread exited with unknown exception\n");
        std::fflush(stderr);
    }
}

void MpegTsSender::runInner() {
    std::shared_ptr<LiveHub::Feed> feed;
    bool setup_tried = false;
    std::int64_t last_try = 0; // 装配失败限频（线程栈变量——本线程独占）

    // 转发速率取证（5s 限频，对齐收端 live-ingest 日志模式——editor 端
    // 发送速率 vs display 端收帧速率对比，定位带宽瓶颈在哪段）；跳 =
    // Feed 已产但只发最新被跳过的帧数（非零 = 编码/网络跟不上采集节奏）
    std::int64_t  stat_ms    = 0;
    std::uint64_t total_sent = 0, win_sent = 0;
    std::uint64_t total_skip = 0;
    std::int64_t  idle_ms    = 0; // 空闲心跳限频（0 = 发帧中）

    // 【2026-12-07 混合驱动（用户追问定案）】按源特性分治：
    //   * 有新帧 → 立即转发（事件驱动全帧率：NDI/Spout 摄像机/引擎源
    //     帧率恒定，60fps 零降采样）；
    //   * 无新帧超 33ms → 补发 latest() 缓存帧（30fps 保活）——WGC 按内
    //     容变化产帧，静止窗口天然零帧率，保活流让收端排程/IDR 节奏恒定。
    // 重复内容 nvenc P 帧仅几 KB、编码 <1ms，保活代价可忽略。
    // PTS 恒用发送本地时钟（见 encodeAndSend）——两种模式下收端排程均平滑。
    constexpr std::int64_t kTickUs = 33333; // 静止保活节拍：30fps（us）
    std::int64_t next_tick_us = 0;

    while (running_.load(std::memory_order_acquire)) {
        feed = feed_.lock();
        if (!feed) break; // Hub 条目已亡：线程自退

        const std::uint64_t v = feed->version();
        const bool has_new = (v != last_version_);

        // 门闩：有新帧立即过（全帧率）；无新帧按 33ms 节拍补帧。2ms 轮询
        // 粒度，PTS 用发送本地时钟打戳，收端 jitter buffer 吸收残差。
        const std::int64_t now_gate = av_gettime();
        if (!has_new && now_gate < next_tick_us) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        if (next_tick_us == 0 || now_gate - next_tick_us > 500'000) {
            next_tick_us = now_gate + kTickUs; // 首拍/线程被饿 >0.5s 后重置
        } else {
            next_tick_us = now_gate + kTickUs; // 补帧/新帧后重置计时
        }

        if (!has_new) {
            // 【2026-11-26 空闲心跳】源停帧/静止可见性：5s 一条。混合驱动
            // 下转发不停（保活重发 latest），仅日志提示源状态。
            if (now_gate - idle_ms >= 5'000'000) {
                idle_ms = now_gate;
                std::fprintf(stderr, "mcast: %s %s\n", url_.c_str(),
                             (av_ != nullptr && av_ok_)
                                 ? "source static (keepalive forwarding)"
                                 : "等待首帧（源未出帧，组播未开始发送）");
                std::fflush(stderr);
            }
        } else {
            idle_ms = 0;
        }
        const LiveFramePtr frame = feed->latest();
        const std::uint64_t new_frames =
            has_new ? (v - last_version_) : 0; // 仅取证用（跳帧计数）
        last_version_ = v;
        if (!frame || frame->w <= 0 || frame->h <= 0) continue;

        // 【2026-12-07 换源 abort 根治】编码会话按首帧尺寸装配后恒不重建
        // ——换源/窗口 resize 后 Feed 新帧尺寸 ≠ 编码器尺寸，nvenc 内部
        // av_assert0 直接 abort（crash-*.txt 实锤栈：avutil abort ←
        // avcodec send_frame ← 本线程；"换源必崩"的真根因）。尺寸变化 →
        // 拆会话，下方惰性装配按新尺寸重建（拆重建 <100ms，换源低频）。
        if (av_ != nullptr && av_ok_ &&
            (frame->w != enc_w_ || frame->h != enc_h_)) {
            std::fprintf(stderr, "mcast: source size changed %dx%d -> %dx%d, rebuilding encode session\n",
                         enc_w_, enc_h_, frame->w, frame->h);
            std::fflush(stderr);
            teardown(); // av_ok_=false → 下方装配分支按新帧重建
        }

        // 惰性装配（首帧按实际分辨率；失败后按 2s 限频重试——设备可能
        // 被其他进程占用后释放）
        if (av_ == nullptr || !av_ok_) {
            const std::int64_t now = av_gettime();
            if (setup_tried && now - last_try < 2'000'000) continue;
            last_try = now;
            setup_tried = true;
            teardown();
            if (!setupEncoder(frame->w, frame->h)) continue;
        }
        if (encodeAndSend(*frame)) {
            ++total_sent;
            ++win_sent;
            total_skip += new_frames - 1;
            // 5s 限频转发取证（跨机排障：与 display 端收帧速率对读）
            const std::int64_t now_ms = std::chrono::duration_cast<
                std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            if (stat_ms == 0) {
                stat_ms = now_ms;
            } else if (now_ms - stat_ms >= 5000) {
                const double secs = double(now_ms - stat_ms) / 1000.0;
                std::fprintf(stderr,
                             "mcast: forward rate %.1f fps (sent %llu skipped %llu)"
                             "%dx%d\n",
                             double(win_sent) / secs,
                             static_cast<unsigned long long>(total_sent),
                             static_cast<unsigned long long>(total_skip),
                             frame->w, frame->h);
                std::fflush(stderr);
                stat_ms  = now_ms;
                win_sent = 0;
            }
        } else {
            // 写包失败（网络异常）或编码失败：拆链重装配（下次帧到达重试）。
            // 【2026-12-07 全屏 CUDA 死亡自愈】编码侧失败（enc_fatal）连续
            // 2 次 = 重建 CUDA context 也救不回（显示模式变化后驱动死亡）
            // → 本会话 ban 掉 nvenc，下一轮 setupEncoder 直接 x264 兜底——
            // display 出画（软编）好过黑屏（硬编复活失败）。
            const bool enc_dead =
                av_ ? av_->enc_fatal : false; // teardown 前取（Av 随重建换新）
            if (enc_dead) {
                ++nvenc_fail_streak_;
                if (nvenc_fail_streak_ >= 2 && !nvenc_banned_) {
                    nvenc_banned_ = true;
                    std::fprintf(stderr,
                                 "mcast: nvenc runtime consecutive failures (CUDA context "
                                 "dead), degrade to libx264 for this session\n");
                    std::fflush(stderr);
                }
            } else {
                nvenc_fail_streak_ = 0; // 网络成功 ≠ 编码复活，但链路活着——
                                        // 编码连击独立计数即可
            }
            std::fprintf(stderr, "mcast: send failed, reassembling %s\n", url_.c_str());
            std::fflush(stderr);
            teardown();
        }
    }
    teardown();
}

// ---------------------------------------------------------------------------
// teardown：释放全部 FFmpeg 句柄（幂等）
// ---------------------------------------------------------------------------
void MpegTsSender::teardown() {
    if (av_ == nullptr) return;
    Av* a = av_.get();
    if (a->mux != nullptr) {
        if (av_ok_ && (a->mux->oformat->flags & AVFMT_NOFILE) == 0)
            av_write_trailer(a->mux); // TS 尾包（尽力——组播无连接语义）
        if (a->mux->pb != nullptr) avio_closep(&a->mux->pb);
        avformat_free_context(a->mux);
        a->mux = nullptr;
    }
    if (a->sws != nullptr) { sws_freeContext(a->sws); a->sws = nullptr; }
    if (a->in  != nullptr) av_frame_free(&a->in);
    if (a->yuv != nullptr) av_frame_free(&a->yuv);
    if (a->pkt != nullptr) av_packet_free(&a->pkt);
    if (a->enc != nullptr) avcodec_free_context(&a->enc);
    av_.reset(); // delete Av（unique_ptr 管理）
    av_ok_ = false;
    enc_w_ = 0; // 会话已拆——尺寸指纹一并失效
    enc_h_ = 0;
    // 【2026-12-07 重建 PTS 连续性】first_pts_us_ 不随会话拆链复位：
    // 编码会话重建（尺寸变化/网络重装配）若重锚，TS 流 PTS 跳回起点
    // ——display 端按 PTS 排程，时间戳回跳 = 帧全排到过去 = 画面卡死
    //（"预览与 display 不一致"实证）。sender 存续期锚恒有效（连续时基）；
    // sender 销毁时成员随之消亡，无需手动复位。
}

} // namespace ms
