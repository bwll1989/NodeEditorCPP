// ============================================================================
//  FfmpegMediaSource.cpp —— FFmpeg 视频解码源实现
//
//  FFmpeg 8.x C API 使用要点（对照代码）：
//    * 现代解码循环（send_packet / receive_frame，3.x 起标准范式）：
//          avcodec_send_packet(codec, pkt)   —— 喂入压缩数据
//          avcodec_receive_frame(codec, fr)  —— 取出解码帧
//      两端均可能返回 EAGAIN（对端需先动作）——本实现的 decodeNext()
//      以 receive 为驱动：EAGAIN 时读包喂入，EOF 时 flush 解码器收尾。
//    * 时间基（time_base）：流级 time_base 是最小时间单位（如 1/15360），
//      本类对外统一【微秒】坐标系，边界处用 av_rescale_q 整数换算
//      （避免浮点误差累积）。
//    * seek 精度：H.264 等编码只能从关键帧起完整解码——av_seek_frame
//      携带 AVSEEK_FLAG_BACKWARD 落到目标前最近关键帧，再顺序解码补齐。
//    * 帧时间戳：优先 best_effort_timestamp（FFmpeg 依容器信息推得的
//      可靠 PTS），缺失退化 frame_->pts，再缺失按帧时长递推。
//
//  日志：诊断统一 fprintf(stderr, "[media] ...")——与 net/asset/display
//  层同一约定（spdlog 迁移计划已放弃，勿再挂此尾注）。
// ============================================================================

#include "media/FfmpegMediaSource.hpp"

#include "runtime/AssetPath.hpp" // 素材归集寻址（2026-11-13）

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <system_error>

#if defined(_WIN32)
#include <windows.h> // HAP worker 线程降优先级（弱机功耗墙治理 2026-12-02）
#endif

// FFmpeg C 头（自身带 __BEGIN_DECLS 的 C++ 保护；显式包裹 extern "C" 更保险）
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libavutil/rational.h>
#include <libswscale/swscale.h>
}

// Vidvox HapCodecSDK（HAP DXT 直传，2026-11-17 阶段1）：hap.h 已自带
// extern "C" 包裹，直接 include。HapDecode 输出裸 DXT 块（GL 压缩纹理格式
// 常量），渲染端 glCompressedTexSubImage2D 直传 GPU。
#include "hap.h"

namespace ms {

// 前向顺序解码的最大跨度（帧数）：media_us 距当前帧 ≤12 帧时直接顺序解码
// 补齐而不 seek——短步进 seek 命中关键帧搜索 + 解码器冲洗反而更贵
// （约 0.4s@30fps）。超过该跨度走 seekTo 关键帧回退分支。
constexpr std::int64_t kMaxForwardDecodeFrames = 12;

// 【回退容差（2026-11-05"瞬发卡顿、越往后越严重"根因修复）】
// 两套时间换算（会话栅格 av_rescale_q vs FFmpeg PTS best_effort 换算）
// 的 floor 舍入可差 1us——实测 media_us=166666 vs pts=166667（差 -1us）
// 时，下方"media_us >= frame_pts_us_"两处判定全部失效，1 微秒的"回退"
// 被当成真回退送进 seekTo：BACKWARD 落 GOP 头关键帧后顺序重解到目标
// （CrabRave GOP=250 帧，实测补齐 5→44 帧随播放位置线性增长，解码拍
// 60~190ms 持续超限）——渲染端补齐期间停旧帧 = 每 200~300ms 一次的
// 瞬发卡顿，且越往后越严重。HAP（全 I 帧）seekTo 落点即目标帧、补齐
// 0 帧，故用户实测 HAP 免疫。
// 容差语义：目标比当前帧 pts 旧 ≤ kBackwardTolUs 时视为"仍在当前帧"
// （显示当前帧，视觉误差 ≤ 4ms 远低于感知阈值），不重解。
constexpr std::int64_t kBackwardTolUs = 4'000;

// 帧号寻址总开关（MS_FRAME_ADDR=0 = 关闭，2026-11-30）：同时控制
// ① frameViewAt 选帧（退化为画最新帧）② maybePrefetchAhead 追帧——
// 超前库存帧在旧行为（画最新帧）下会被画成"未来帧"，回退必须两处
// 同关才是完整旧行为（实测回归：只关选帧时 10/20 拍画到未来帧）。
static bool frameAddressingEnabled() {
    static const bool on = [] {
        const char* e = std::getenv("MS_FRAME_ADDR");
        return !(e && std::string_view(e) == "0");
    }();
    return on;
}

// ---------------------------------------------------------------------------
// 【瞬卡探针 2026-11-05】produce 分支观测
//
// 定位目标："越往后越严重的瞬时卡顿、HAP 免疫"。
// 稳态播放的期望形态 = 绝大多数调用走缓存命中，每越过一个帧界一次
// 前向小步（补 1~2 帧，1~4ms）；若出现 seekTo，说明 media_us 相对当前
// 帧跳差超过 12 帧（200ms@60fps）——要么会话时钟/播放头跳变，要么解码
// 吞吐追不上实时（差值持续累积 → 每拍全 GOP 重解 → 越追越远，与用户
// 症状完全吻合）。
//
// 输出两种打点（全部 MS_CANVAS_DBG=1 门控，常态零开销）：
//   * [probe] 5s 汇总：三分支增量计数（seek 增量 >0 即异常信号）；
//   * [probe] seek 单次详打（200ms 节流防风暴）：跳差/补齐帧数/耗时
//     ——跳差一次性大跳 = 时钟跳变；持续中小跳差 = 追帧恶性循环。
// 计数为进程级（多源实例共享——观测总量足够）。
// ---------------------------------------------------------------------------
const bool g_probe_on = std::getenv("MS_CANVAS_DBG") != nullptr;
std::atomic<std::uint64_t> g_prod_cache{0}; ///< 缓存命中次数（窗口增量）
std::atomic<std::uint64_t> g_prod_fwd{0};   ///< 前向小步次数
std::atomic<std::uint64_t> g_prod_seek{0};  ///< seekTo 次数（稳态应≈0）

/// 当前单调时钟毫秒（探针节流/计时共用）
static std::int64_t probeNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// 【临时诊断 2026-12-01】当前线程 id（HAP 并行线程生命周期取证）
static std::size_t probeTid() {
    return std::hash<std::thread::id>{}(std::this_thread::get_id());
}

/// 5s 窗口汇总打点（produce 三分支末尾各调用一次；CAS 抢窗口防并发重复）
static void probeSummaryTick() {
    static std::atomic<std::int64_t> s_last_ms{0};
    const std::int64_t now = probeNowMs();
    std::int64_t expected = s_last_ms.load(std::memory_order_relaxed);
    if (now - expected < 5000) return;
    // CAS 抢窗口：多实例并发调用时只有一个线程真正打印（其余正常计数）
    if (!s_last_ms.compare_exchange_strong(expected, now)) return;
    const std::uint64_t c = g_prod_cache.exchange(0, std::memory_order_relaxed);
    const std::uint64_t f = g_prod_fwd.exchange(0, std::memory_order_relaxed);
    const std::uint64_t s = g_prod_seek.exchange(0, std::memory_order_relaxed);
    std::fprintf(stderr,
                 "probe: 5s output mix: cache=%llu fwd=%llu seek=%llu%s\n",
                 static_cast<unsigned long long>(c),
                 static_cast<unsigned long long>(f),
                 static_cast<unsigned long long>(s),
                 s > 0 ? "  ←★稳态不应出现 seek！" : "");
    std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// 构造 / 析构
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// 发布槽深度配置（2026-12-02 满速前瞻）：MS_RING_SLOTS 环境变量覆盖，
// 默认 6（领先 ≤4 帧 + 回看 2 帧，1080p RGBA ≈ 50MB/路、Hap5 DXT ≈
// 12MB/路、NV12 ≈ 19MB/路）。弱机/NVDEC surface 池紧张时设 3 退回
// 旧行为量级。静态缓存一次——所有实例同策略，避免逐实例 getenv。
// ---------------------------------------------------------------------------
static int publishRingSlotsConfigured() {
    static const int n = [] {
        int v = 6;
        if (const char* e = std::getenv("MS_RING_SLOTS")) {
            const int parsed = std::atoi(e);
            if (parsed > 0) v = parsed;
        }
        if (v < 3) v = 3;
        if (v > kPublishRingSlotsMax) v = kPublishRingSlotsMax;
        return v;
    }();
    return n;
}

FfmpegMediaSource::FfmpegMediaSource(std::string assets_root, AssetKind kind,
                                     HwAccelConfig hw)
    : assets_root_(std::move(assets_root)), kind_(kind), hw_cfg_(hw),
      ring_size_(publishRingSlotsConfigured()) {}

FfmpegMediaSource::~FfmpegMediaSource() {
    release(); // RAII 兜底：全部 FFmpeg 句柄安全释放
}

// ---------------------------------------------------------------------------
// get_format 回调 —— 解码器从候选像素格式中选出硬解输出格式
//
// codec->opaque 携带目标 hw 像素格式（int 化的 AVPixelFormat）：回调在
// avcodec_open2 期间被解码器调用一次，从驱动实际支持的候选列表里挑出
// 我们要的后端。未命中时返回列表首个格式（软件格式）——驱动侧异常时
// 自然退化为软解输出，而非打开失败（尽力播放优先）。
// ---------------------------------------------------------------------------
static enum AVPixelFormat pickHwPixFmt(AVCodecContext* ctx,
                                       const enum AVPixelFormat* fmts) {
    const int target = static_cast<int>(
        reinterpret_cast<intptr_t>(ctx->opaque));
    for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
        if (static_cast<int>(*p) == target) return *p; // 命中硬解格式
    // 兜底①：选第一个【软件】格式而非盲目 fmts[0]——候选列表里硬件
    // 格式通常排在前面，fmts[0] 可能是"另一个"硬解格式（如请求 CUDA
    // 但候选只给了 VAAPI）：返回它帧会落进未预期的 GPU 容器，下游
    // convertToRgba 按软解路径 sws 处理必然失败。软件格式才是安全回退
    // （尽力播放优先：驱动侧异常时自然退化为软解输出）。
    for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p) {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*p);
        if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *p;
    }
    return fmts[0]; // 理论不可达：解码器候选列表必含软件格式（最后防线）
}

// ---------------------------------------------------------------------------
// tryEnableHwAccel —— 第①阶段硬解抽象层：探测并挂接硬解设备
//
// 步骤（任一步失败 → 清理并静默回退软解，不改既有行为）：
//   1. 由 hw_cfg_.type 构造候选链（Auto = 平台探测链，逐个尝试）；
//   2. 遍历解码器 avcodec_get_hw_config：确认其支持该后端
//      （HW_CONFIG_METHOD_HW_DEVICE_CTX + 像素格式匹配）；
//   3. av_hwdevice_ctx_create 创建设备上下文（FFmpeg 动态加载驱动侧
//      API——D3D11VA 用系统 d3d11.dll、CUDA 用驱动 nvcuvid/libcuda，
//      无需任何 SDK 安装，部署机装显卡驱动即可）；
//   4. 挂接 codec_->hw_device_ctx（引用 +1）与 get_format 回调。
// 生效后 decodeNext 收到的 frame_->format == hw_pix_fmt_（GPU 帧容器），
// 由 convertToRgba 统一下载回系统内存——渲染侧零感知。
// ---------------------------------------------------------------------------
void FfmpegMediaSource::tryEnableHwAccel(const AVCodec* dec) {
    if (hw_cfg_.type == HwAccelType::Soft || dec == nullptr) return;

    // ---- 1. 候选链：显式类型单候选；Auto 按平台展开探测顺序 ----
    HwAccelType chain[2] = {HwAccelType::Soft, HwAccelType::Soft};
    int chain_n = 0;
    if (hw_cfg_.type == HwAccelType::Auto) {
#if defined(_WIN32)
        // Windows：NVIDIA 机器优先 CUDA/NVDEC（GL 0 拷贝互操作唯一后端），
        // 非 NVIDIA 机器 CUDA 设备创建失败（毫秒级）落 D3D11VA（全厂商硬解
        // 兜底）。【2026-11-20 顺序修订】旧链 D3D11VA→CUDA 会让 N 卡机器
        // 恒命中 D3D11VA（硬解下载路径，GPU→CPU 读回比软解还慢）永远拿
        // 不到 0 拷贝；CUDA 失败代价仅毫秒级设备创建尝试，先试 CUDA 无损。
        chain[chain_n++] = HwAccelType::Cuda;
        chain[chain_n++] = HwAccelType::D3D11VA;
#elif defined(__ANDROID__)
        chain[chain_n++] = HwAccelType::MediaCodec; // Android 唯一系统后端
#else
        // Linux/其他：VAAPI（Intel/AMD）优先，NVIDIA 机器退 CUDA
        chain[chain_n++] = HwAccelType::Vaapi;
        chain[chain_n++] = HwAccelType::Cuda;
#endif
    } else {
        chain[chain_n++] = hw_cfg_.type; // 显式指定：单候选
    }

    // 逐候选失败原因留痕（两类"不可用"处置完全不同）：
    //   A. 解码器不提供该硬解后端（avcodec_get_hw_config 枚举不到）——
    //      编码格式的固有属性（如 HAP 仅 CPU 解码、MPEG2 无 D3D11VA 变体），
    //      换 hw_accel 配置也无效；
    //   B. 设备创建失败（av_hwdevice_ctx_create）——驱动/环境问题
    //      （无 N 卡配 cuda、驱动过旧、会话不支持），换后端或装驱动可解。
    char why[256] = "无候选后端";
    for (int i = 0; i < chain_n; ++i) {
        // ---- 后端 → FFmpeg 像素格式 / 设备类型映射 ----
        enum AVPixelFormat pix = AV_PIX_FMT_NONE;
        enum AVHWDeviceType dev = AV_HWDEVICE_TYPE_NONE;
        switch (chain[i]) {
            case HwAccelType::D3D11VA:
                pix = AV_PIX_FMT_D3D11; dev = AV_HWDEVICE_TYPE_D3D11VA; break;
            case HwAccelType::Cuda:
                pix = AV_PIX_FMT_CUDA;  dev = AV_HWDEVICE_TYPE_CUDA;    break;
            case HwAccelType::Vaapi:
                pix = AV_PIX_FMT_VAAPI; dev = AV_HWDEVICE_TYPE_VAAPI;   break;
            case HwAccelType::MediaCodec:
                pix = AV_PIX_FMT_MEDIACODEC;
                dev = AV_HWDEVICE_TYPE_MEDIACODEC;                      break;
            default:
                continue; // Soft/Auto 不作为具体候选
        }

        // ---- 2. 解码器能力：是否提供该后端的 hw 配置 ----
        bool supported = false;
        for (int k = 0;; ++k) {
            const AVCodecHWConfig* cfg = avcodec_get_hw_config(dec, k);
            if (cfg == nullptr) break; // 枚举尽：解码器不支持该后端
            if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0 &&
                cfg->pix_fmt == pix) {
                supported = true;
                break;
            }
        }
        if (!supported) {
            std::snprintf(why, sizeof(why),
                          "decoder %s has no %s hwaccel (this codec usually supports"
                          " CPU decoding only; switching hw_accel won\'t help)",
                          dec->name != nullptr ? dec->name : "?",
                          HwAccelConfig::typeName(chain[i]));
            continue;
        }

        // ---- 3. 创建设备上下文（失败 = 环境无该硬解能力，试下一候选）----
        AVBufferRef* dev_ref = nullptr;
        if (av_hwdevice_ctx_create(&dev_ref, dev, nullptr, nullptr, 0) < 0) {
            std::snprintf(why, sizeof(why),
                          "%s device creation failed (driver/env lacks this hwaccel capability,"
                          "try another hw_accel backend or update the GPU driver)",
                          HwAccelConfig::typeName(chain[i]));
            continue;
        }

        // ---- 4. 挂接解码上下文（调用点在 alloc/parameters 之后、open2 之前）----
        // hw_device_ctx 引用 +1（codec 释放时自动 unref）；get_format 经
        // opaque 携带目标像素格式；设备引用另存 hw_device_ 供 release 兜底。
        hw_device_              = dev_ref;
        hw_pix_fmt_             = static_cast<int>(pix);
        hw_type_                = chain[i];
        hw_active_              = true;
        codec_->hw_device_ctx   = av_buffer_ref(hw_device_);
        codec_->get_format      = pickHwPixFmt;
        codec_->opaque = reinterpret_cast<void*>(
            static_cast<intptr_t>(hw_pix_fmt_));
        std::fprintf(stderr, "media: decode path: hw (%s: %s)\n",
                     HwAccelConfig::typeName(hw_type_),
                     av_hwdevice_get_type_name(dev));
        return;
    }

    // 全部候选失败：保持软解（行为与未配置硬解完全一致）——
    // 日志带具体原因 + 配置值，用户一眼可辨"格式不支持"还是"环境不支持"
    std::fprintf(stderr, "media: decode path: sw (%s; hw_accel=%s)\n",
                 why, HwAccelConfig::typeName(hw_cfg_.type));
}

// ---------------------------------------------------------------------------
// handleHwFailure —— 硬解连续失败自愈（2026-11-20 display 视频不刷新修复）
//
// 【动机】现场实锤"display 视频不刷新但音频正常、机器相关"的解码侧形态
// 之一：硬解设备创建成功（探测通过）但逐帧产出持续失败——驱动异常 /
// NVDEC surface 池损坏 / 双显卡跨总线拷贝坏 / 远程会话渲染链异常等。
// 旧实现单帧失败仅丢弃重试，若失败持续则**永久停帧**（发布槽滞留旧画面
// 或空），音频链完全独立照常出声——用户观感"视频不刷新音频正常"。
//
// 【语义】hw_active_ 期间连续失败计数（成功一帧清零）；达 90 帧（60fps
// 约 1.5s / 30fps 约 3s——远超瞬时抖动、又不至于长时间黑屏）即判定
// 硬解环境坏：硬解意图改 Soft → release + prepare(last_asset_) 重建
// 软解上下文（FF_THREAD_FRAME 多线程），此后播放自愈。软解路径不计数
// ——软解坏（坏碟/CPU 满载）换后端无意义，维持既有单帧丢弃语义。
// prepare 重入安全：降级后 hw_cfg_.type=Soft，重建期再失败不会二次触发。
// ---------------------------------------------------------------------------
void FfmpegMediaSource::handleHwFailure(const char* why) {
    if (!hw_active_) return;                       // 软解/HAP 不计数
    if (++hw_fail_streak_ < 90) return;            // 阈值内：按既有语义重试
    hw_fail_streak_ = 0;
    const std::string backend = HwAccelConfig::typeName(hw_type_);
    std::fprintf(stderr,
                 "\n[media] hwaccel failed 90 frames in a row (%s; backend %s) -- hwaccel env"
                 "judged broken; auto-fallback to soft decode and rebuild decoder context (playback self-heals, no restart needed)\n\n",
                 why, backend.c_str());
    std::fflush(stderr);
    hw_cfg_.type = HwAccelType::Soft;              // 降级意图：重建不再探测
    if (!has_last_asset_) { release(); return; }   // 无快照（理论不可达）：兜底停机
    Asset a = last_asset_;                         // 值拷贝快照（release 不触碰）
    release();
    if (!prepare(a)) {
        std::fprintf(stderr, "media: sw re-init failed (asset unavailable?): %s\n",
                     a.path.c_str());
        std::fflush(stderr);
    }
}

// ---------------------------------------------------------------------------
// prepare —— 打开素材并建立解码上下文（可重复调用：先释放旧上下文）
// ---------------------------------------------------------------------------
bool FfmpegMediaSource::prepare(const Asset& asset) {
    release(); // 幂等重置（AVFrame/AVPacket 复用缓冲随上下文一起重建）

    // 自愈重建快照（2026-11-20 硬解失败自愈降级）：保存素材副本供
    // handleHwFailure 运行中重建软解上下文（Asset 是纯值类型，拷贝安全）。
    last_asset_    = asset;
    has_last_asset_ = true;
    hw_fail_streak_ = 0; // 重建即新会话：自愈计数清零（防跨重建残留误触发）

    // ---- 1. 拼接完整路径：素材根目录 + 相对路径（'/' 在 Windows 下通用）----
    // 【2026-11-13 归集寻址】收敛进 runtime/AssetPath.hpp::assetResolvePath
    //——绝对路径素材先探 display 归集副本（assets_root/文件名，下载保存
    // 落点），命中即读副本（display 目录自含分发）；未命中回退原绝对路径
    //（同机常态——原文件在 → 零下载直读）。相对路径仍拼 assets_root
    //（.show/standalone 语义）。原"盘符/UNC 直通"裸分支退役（四处手写
    // 判定收敛单一真相；编码坑统一在 AssetPath.hpp 的 char8_t 构造处理）。
    const std::string full = ms::assetResolvePath(assets_root_, asset.path);

    // ---- 2. 存在性预检（给出比 avformat_open_input 更明确的失败原因）----
    //    protobuf string 恒为 UTF-8：以 char8_t 语义构造 path，
    //    绕开 MSVC 窄字符默认 ANSI 编码的隐式转换坑。
    const std::filesystem::path fsp(reinterpret_cast<const char8_t*>(full.c_str()));
    std::error_code ec;
    if (!std::filesystem::exists(fsp, ec) || ec) {
        std::fprintf(stderr, "media: asset file not found: %s\n", full.c_str());
        return false;
    }

    // ---- 3. 打开容器 + 探测流信息（编解码参数/时长/帧率在探测后可信）----
    int ret = avformat_open_input(&fmt_, full.c_str(), nullptr, nullptr);
    if (ret < 0) {
        char err[128];
        av_strerror(ret, err, sizeof(err));
        std::fprintf(stderr, "media: failed to open container (%s): %s\n", err, full.c_str());
        return release(), false;
    }
    if (avformat_find_stream_info(fmt_, nullptr) < 0) {
        std::fprintf(stderr, "media: stream probe failed: %s\n", full.c_str());
        return release(), false;
    }

    // ---- 4. 选最优视频流（多视频流时取缺省首选）+ HAP 直传探测（阶段1）----
    // av_find_best_stream 不带解码器出参：无 hapdec 的 FFmpeg 构建不应
    // 拦住 DXT 直传路径（直传不需要 avcodec 解码器）；非 HAP 流再手动
    // 查找解码器（选流已由本调用完成，行为与带出参时等价）。
    stream_index_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (stream_index_ < 0) {
        std::fprintf(stderr, "media: no usable video stream: %s\n", full.c_str());
        return release(), false;
    }
    const AVStream* st = fmt_->streams[stream_index_];

    // HAP 探测 + 变体门禁（2026-11-23 花屏根修）：codec_id 命中
    // AV_CODEC_ID_HAP 的变体有 Hap1/Hap5/HapY/HapM，但 DXT 直传仅对
    // Hap1（DXT1，RGB 空间）与 Hap5（HAP Alpha，DXT5，RGBA 空间）正确——
    // HapY（HAP Q）与 HapM（HAP Q Alpha）的 DXT5 块承载 **YCoCg 色彩空间**
    // 数据，直传后渲染端按 RGBA 采样 = 绿黄噪点马赛克花屏（实测
    // CrabRave.mov codec_tag=HapY 复现，其余播放器正常）。YCoCg→RGB 需
    // 渲染端 shader 专用变换（阶段2 待做），在此之前这两变体回落
    // avcodec 软解：FFmpeg hap 解码器原生支持 HapY/HapM（输出 rgb0），
    // 走既有 swscale 全链，正确性优先。
    // codec_tag 值 = AV_RL32(fourcc)：'Hap1'=0x31706148、'Hap5'=0x35706148、
    // 'HapY'=0x59706148、'HapM'=0x4D706148（实测 ffprobe 与 MKTAG 同序）。
    const std::uint32_t hap_tag = st->codecpar->codec_tag;
    const bool hap_variant_dxt_safe =
        (hap_tag == 0x31706148u) ||  // 'Hap1'
        (hap_tag == 0x35706148u);    // 'Hap5'
    hap_active_ = (st->codecpar->codec_id == AV_CODEC_ID_HAP) &&
                  hap_variant_dxt_safe && dxtPassthroughEnabled();
    if (st->codecpar->codec_id == AV_CODEC_ID_HAP && !hap_variant_dxt_safe) {
        std::fprintf(stderr,
                     "media: HAP variant codec_tag=0x%08X (HapY/HapM, YCoCg space)"
                     "no DXT passthrough, fall back to avcodec soft decode\n",
                     hap_tag);
    }

    const AVCodec* dec = nullptr;
    if (!hap_active_) {
        // ---- 5. 建解码上下文：参数从流 side-data 拷贝（extradata 等自动带上）----
        dec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!dec) {
            std::fprintf(stderr, "media: no decoder for codec_id=%d: %s\n",
                         static_cast<int>(st->codecpar->codec_id), full.c_str());
            return release(), false;
        }
        codec_ = avcodec_alloc_context3(dec);
        if (!codec_) return release(), false;
        if (avcodec_parameters_to_context(codec_, st->codecpar) < 0) {
            std::fprintf(stderr, "media: codec param copy failed (%s): %s\n",
                         dec->name, full.c_str());
            return release(), false;
        }

        // ---- 4.6 硬解探测与挂接（第①阶段硬解抽象层；失败静默回退软解）----
        // 在 avcodec_open2 之前：向解码上下文挂 hw_device_ctx + get_format 回调。
        // 任一步失败（无独显/驱动旧/后端不支持该 codec）均清理干净，保持与
        // 既有软解路径逐位一致的行为。
        tryEnableHwAccel(dec);

        // ---- 4.7 多线程软解（2026-11-05 seek 跳帧修复）----------------------
        // 跳转/暂停的"停顿后瞬移"体感 = 从关键帧顺序补齐到目标帧的真实耗时
        // （1080p GOP 250 实测 224~237ms/次——单帧 2~4ms × 最多百余帧补齐）。
        // frame-level 多线程把补齐流水线并行化（4~6× 吞吐），跳转停顿等比
        // 缩短，是"跳帧感"的最大单项改善。
        //   * 仅软解路径启用：硬解（hw_active_）由 GPU 解码（单帧微秒级）无
        //     此瓶颈，且 FFmpeg 硬解与 frame-threading 不兼容（open2 直接拒绝）；
        //   * thread_count=0 = 按 CPU 核数自动；FF_THREAD_FRAME 对"从关键帧
        //     连续补齐"的 seek 场景收益最大，代价 n-1 帧流水线延迟——补齐
        //     循环按 pts 判断收尾、输出帧序与串行一致，语义零变化。
        if (!hw_active_) {
#ifdef __ANDROID__
            // 【Android 2026-11-24】容器环境（卓易通/Anco）内存配额紧：
            // thread_count=0 按宿主核数自动（麒麟 12 核）= 每视频源 n 份
            // 解码器上下文副本 + n-1 帧流水线缓冲（1080p yuv420p ≈ 36MB
            // /源），多视频并发直击容器 OOM/低内存击杀（"同步视频即崩、
            // 删视频即稳"的主嫌疑）。钳到 4：流水线缓冲降到 ~12MB/源，
            // seek 补齐吞吐仍有 4× 收益；桌面 Windows 保持自动。
            codec_->thread_count = 4;
#else
            codec_->thread_count = 0; // 0 = 自动（按 CPU 核数）
#endif
            codec_->thread_type  = FF_THREAD_FRAME;
        }

        if (avcodec_open2(codec_, dec, nullptr) < 0) {
            std::fprintf(stderr, "media: codec init failed (%s): %s\n", dec->name, full.c_str());
            return release(), false;
        }
    } else {
        // HAP 直传输出缓冲：按 16B/块上限预分配（DXT5 布局；DXT1 实际
        // 8B/块——容量按上限保证任何单纹理 Hap 变体都放得下；后续帧
        // HapDecode 复用此缓冲，实际长度由 outputBufferBytesUsed 返回）。
        const int bx = (st->codecpar->width + 3) / 4;
        const int by = (st->codecpar->height + 3) / 4;
        dxt_max_bytes_ = static_cast<std::size_t>(bx) * by * 16;
        dxt_.assign(dxt_max_bytes_, 0);
        std::fprintf(stderr,
                     "media: decode path: HAP DXT passthrough (%dx%d, skipping full avcodec decompression chain)\n",
                     st->codecpar->width, st->codecpar->height);
        startHapWorkers(); // 帧级并行（MS_HAP_WORKERS>1 时；≤1 保持串行）
    }

    // ---- 6. 提取流元数据（尺寸/时间基/帧率/时长/媒体起点）----
    // HAP 直传不建解码上下文：尺寸取自流 codecpar（find_stream_info 后可信）
    width_  = hap_active_ ? st->codecpar->width  : codec_->width;
    height_ = hap_active_ ? st->codecpar->height : codec_->height;
    tb_num_ = st->time_base.num;
    tb_den_ = st->time_base.den;
    if (width_ <= 0 || height_ <= 0 || tb_den_ <= 0) {
        std::fprintf(stderr, "media: invalid stream metadata (w=%d h=%d tb=%d/%d)\n",
                     width_, height_, tb_num_, tb_den_);
        return release(), false;
    }
    const AVRational tb{tb_num_, tb_den_};

    // 单帧显示时长：avg_frame_rate 优先（反映真实节拍），退化 r_frame_rate；
    // 均无效时按 30fps 兜底（33.3ms）——仅影响缓存命中判断的精度。
    // 【den 校验 2026-11-20】num>0 而 den<=0 的病态流（封装异常）会让
    // av_inv_q 产生 0/0 → 除零 UB——num 与 den 同时有效才采用。
    const AVRational fps = (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0)
                               ? st->avg_frame_rate
                               : st->r_frame_rate;
    frame_span_us_ = (fps.num > 0 && fps.den > 0)
        ? av_rescale_q(1, av_inv_q(fps), AVRational{1, AV_TIME_BASE})
        : 33'333;
    // 素材帧率原值（无兜底——无效流给 0，导入探测/pulldown 形态提示
    // 需要"真实值或无"语义，与 frame_span_us_ 的 30 兜底刻意不同）
    fps_ = (fps.num > 0 && fps.den > 0) ? av_q2d(fps) : 0.0;

    // 时长：流级（time_base 单位）优先，退化容器级（AV_TIME_BASE 微秒）
    if (st->duration != AV_NOPTS_VALUE && st->duration > 0)
        duration_us_ = av_rescale_q(st->duration, tb, AVRational{1, AV_TIME_BASE});
    else if (fmt_->duration != AV_NOPTS_VALUE && fmt_->duration > 0)
        duration_us_ = fmt_->duration;

    // 媒体起点（容器 start_time，AV_TIME_BASE 微秒单位）→ 流时间基，
    // 供 seek 目标换算与帧 PTS → 素材内部时间的偏移校正。
    // testsrc 等常规封装 start_time=0；部分 TS/MOV 流起点非 0，必须校正。
    start_pts_ = (fmt_->start_time != AV_NOPTS_VALUE)
        ? av_rescale_q(fmt_->start_time, AVRational{1, AV_TIME_BASE}, tb)
        : 0;

    // ---- 6.5 单图判定（2026-11-05 图片不显示根因修复）--------------------
    // 管道 demuxer（png_pipe/jpeg_pipe/bmp_pipe/webp_pipe/tiff_pipe…）与
    // image2（单文件 .jpg 常命中）都是"整流仅一帧、无时间轴"的封装：
    //   * av_seek_frame 对 png_pipe 仅 ts=0 能回卷（ts>0 返回失败）；
    //   * 对 image2 更是"返回 0 假成功但流位置仍在 EOF"（最小复现实证）。
    // 后果：播放中首次 produce(media_us>0)（has_frame_=false）走 seekTo
    // 分支 → 必然失败且无旧帧可保 → 图片片段在 display 端永不发布帧
    // （composeFrame 恒 no_frame 占位）。单图特判见 produce() 顶部——
    // 完全绕过缓存区间/补齐/seek 三分支。动画 GIF（gif demuxer）不在
    // 判定内，保留逐帧动画语义。image2 序列（logo_%03d.png）本工程
    // 不导入（makeAssetFromFile 仅单文件选择），不受影响。
    // 【与 kind 的关系】kind_==Image 是必要条件（防御：Video 类素材
    // 理论上不会命中这些 demuxer，但判定保持保守）。
    {
        const char* dmx =
            (fmt_->iformat != nullptr && fmt_->iformat->name != nullptr)
                ? fmt_->iformat->name : "";
        single_frame_media_ = (kind_ == AssetKind::Image) &&
                              (std::strstr(dmx, "image2") != nullptr ||
                               std::strstr(dmx, "_pipe") != nullptr);
    }

    // ---- 7. 复用缓冲：解码帧与压缩包各一块，全程复用（零逐帧分配）----
    frame_ = av_frame_alloc();
    pkt_   = av_packet_alloc();
    if (!frame_ || !pkt_) return release(), false;

    // ---- 8. 单图首帧预解码（2026-11-05）----------------------------------
    // find_stream_info 已消费掉唯一的包（流位置在 EOF），而 av_seek_frame
    // 对 image2 假成功不回卷、对 png_pipe 仅 ts=0 有效——统一用 avio 直卷
    // 文件头（文件式 AVIO 恒可 seek），再解出唯一一帧并发布。此后
    // produce 任意 media_us 恒缓存命中（单图快速路径），图片"任意时长
    // 显示"语义从此处一步到位。prepare 失败 = 素材真不可用（坏图），
    // 显式报错而非静默黑屏。
    if (single_frame_media_) {
        bool ok = false;
        if (fmt_->pb != nullptr && avio_seek(fmt_->pb, 0, SEEK_SET) >= 0) {
            avcodec_flush_buffers(codec_); // 解码器复位（丢弃探测期残留）
            flushed_  = false;
            at_eof_   = false;
            ok = decodeNext(); // 转换 + 发布（suppress_publish_ 未置位）
        }
        if (!ok) {
            std::fprintf(stderr, "media: image first-frame decode failed: %s\n",
                         full.c_str());
            return release(), false;
        }
    }

    return true;
}

// ---------------------------------------------------------------------------
// produce —— 取素材内部时间 media_us 的当前帧（缓存命中零解码）
//
// 三分支（按代价递增）：
//   1. 缓存命中：target ∈ 当前帧显示区间 [pts, pts+span) → 直接返回；
//   2. 前向小步（≤kMaxForwardDecodeFrames 帧）：顺序解码补齐，无 seek 开销；
//   3. seekTo：BACKWARD 落目标前最近关键帧 + 解码器冲洗 + 顺序补齐。
//
// 时间语义（一致性保证）：CFR（恒定帧率）素材下帧显示区间精确为
//   [i/fps, (i+1)/fps)，无论调用方经"顺序推进"还是"seek 跳变"到达同一
//   media_us，解出的帧唯一（test_seek_consistency.cpp 逐编码固化断言）。
// VFR（可变帧率）已知限制：span 取平均帧率——帧间隔不均时可能多解一帧
//   停在比目标晚的帧上（画面仍取该时刻最近显示帧，不会花屏/卡死）；
//   VFR 素材在媒体服务器场景罕见，精度损失可接受（文档化，不引入
//   逐帧索引的复杂度）。
// ---------------------------------------------------------------------------
bool FfmpegMediaSource::produce(std::int64_t media_us) {
    if (!fmt_ || (!codec_ && !hap_active_)) return false; // 未 prepare

    // 越界钳制到 [0, duration)：正常路径由 TimelineEngine 保证在 clip 区间内，
    // 此处防御调用方越界时退化为播尾帧而非返回失败。
    if (media_us < 0) media_us = 0;
    if (duration_us_ > 0 && media_us >= duration_us_) media_us = duration_us_ - 1;
    const std::int64_t prev_target_us = last_target_us_;
    last_target_us_ = media_us; // 水位线判据基准（见 maybePrefetchAhead）

    // ---- 【帧号寻址短路（2026-11-30）】预取领先造成的"伪回退"拦截 ----------
    // 三个条件缺一不可：
    //   ① frame_pts_us_ > media_us+tol：解码位置【超前】目标——这是伪回退
    //     的定义（下方回退分支会把"目标比当前帧旧"误判成回退 seek）。若
    //     解码位置落后目标（前向大跳），旧帧 pts ≤ 目标恒真但那是"需要
    //     补齐"而非"库存覆盖"——不短路（漏此条件 = 前向大跳被拦截成
    //     不解码，画面靠预取逐帧爬行，实测 7.5s 跳差爬行 1.8s）。
    //   ② media_us ≥ prev_target−tol：时间轴未倒退（预取领先时目标单调
    //     前进）。真实回退（拖播放头/重锚/STOP）照走 seekTo。
    //   ③ 环形已有 pts ≤ media_us 的帧：选帧库存覆盖目标，渲染端自选。
    if (has_frame_ && frame_pts_us_ > media_us + kBackwardTolUs &&
        media_us >= prev_target_us - kBackwardTolUs &&
        ringCountAtOrBefore(media_us) > 0) {
        if (g_probe_on) {
            g_prod_cache.fetch_add(1, std::memory_order_relaxed);
            probeSummaryTick();
        }
        maybePrefetchAhead(); // 水位线内继续追帧（解码推进不中断）
        return true;
    }

    // ---- 0. 单图快速路径（2026-11-05 图片不显示根因修复）------------------
    // png_pipe/image2 等单图 demuxer 无时间轴（判定与理由见 prepare 步骤
    // 6.5）：prepare 期已解出并发布唯一一帧——任意 media_us 恒显示该帧，
    // 与"播尾停留"EOF 扩展语义一致。绝不走下方缓存区间/前向补齐/seek
    // 三分支：seekTo 对 png_pipe 仅 ts=0 有效、对 image2 假成功——播放中
    // 首次 produce(t>0)（has_frame_=false）会在这里静默失败，图片从此
    // 永不显示（display 端 composeFrame 恒 no_frame，E2E 实证）。
    if (single_frame_media_) {
        if (has_frame_) return true;      // prepare 已发布：恒命中
        if (!decodeNext()) return false;  // 防御：prepare 未解出时补解
        return has_frame_;
    }

    // 缓存命中：当前帧显示区间 [pts-tol, pts+span) 覆盖目标 → 不解码。
    // 【tol 回退容差】两套时间换算的舍入可差 1us（见 kBackwardTolUs 注）：
    // 目标比 pts 旧 ≤ tol 时直接显示当前帧（视觉误差 ≤ 4ms 无感），避免
    // 微量回退被踢进 seekTo 全 GOP 重解。
    // 【EOF 特例】已消费到流尾后无更多帧，显示区间扩展为 [pts, +∞)——
    // 单帧媒体（图片视频）/播尾停留不再每帧重复走 seek+decode 失败路径
    if (has_frame_ &&
        ((at_eof_ && media_us >= frame_pts_us_ - kBackwardTolUs) ||
         (media_us >= frame_pts_us_ - kBackwardTolUs &&
          media_us < frame_pts_us_ + frame_span_us_))) {
        if (g_probe_on) {
            g_prod_cache.fetch_add(1, std::memory_order_relaxed);
            probeSummaryTick();
        }
        // 【满速前瞻 2026-12-02】本拍零解码 → 水位线追帧进环形槽
        //（解码领先渲染目标攒深库存，渲染端选帧才能拿到精确目标帧）
        maybePrefetchAhead();
        return true;
    }

    // 前向小步（≤kMaxForwardDecodeFrames 帧）：顺序解码补齐——
    // 短步进 seek 命中关键帧搜索反而更贵；大跳跃走 seekTo 分支。
    // 【发布抑制（2026-11-05 暂停"快放"修复）】补齐期间中间帧不发布：
    // 此前每解一帧立即进发布槽，渲染端 paint 连续拉到中间帧——暂停/
    // 跳转后画面表现为"先停早一点、再快速播放追到目标位"（HAP 全 I
    // 帧零补齐故无感，H.264 补齐帧数越多快放越明显）。抑制后渲染端
    // 停在旧帧直到目标帧一次性发布（视觉 = 停顿后瞬跳，与时间码语义
    // 一致）。附带收益：中间帧跳过 sws_scale/GPU clone，补齐更快。
    if (has_frame_ && media_us >= frame_pts_us_ &&
        media_us - frame_pts_us_ <= frame_span_us_ * kMaxForwardDecodeFrames) {
        suppress_publish_ = true;
        std::int64_t probe_frames = 0; // 探针：本次补齐帧数
        while (has_frame_ && frame_pts_us_ + frame_span_us_ <= media_us) {
            if (!decodeNext()) break; // EOF：保留最后一帧
            ++probe_frames;
        }
        suppress_publish_ = false;
        if (g_probe_on) {
            g_prod_fwd.fetch_add(1, std::memory_order_relaxed);
            // 补齐 >2 帧 = 解码吞吐追不上实时（稳态每帧界只补 1~2 帧）——
            // 配合 5s 汇总的 fwd 频率判断是否进入"追帧恶性循环"
            if (probe_frames > 2) {
                static std::atomic<std::int64_t> s_last{0};
                const std::int64_t now = probeNowMs();
                std::int64_t prev = s_last.load(std::memory_order_relaxed);
                if (now - prev >= 500 &&
                    s_last.compare_exchange_strong(prev, now)) {
                    std::fprintf(stderr,
                                 "probe: forward catch-up %lld frames (>2 = decode cannot keep up"
                                 "with realtime, lag %lldus)\n",
                                 static_cast<long long>(probe_frames),
                                 static_cast<long long>(media_us -
                                                        frame_pts_us_));
                    std::fflush(stderr);
                }
            }
            probeSummaryTick();
        }
        if (has_frame_) publishCurrentFrame(); // 目标帧（最后解出的帧）补发布（域分发）
        return has_frame_;
    }

    // 回退 / 首次取帧 / 大步前跳：seek 关键帧 + 顺序解码到目标
    // 【关键帧先行（2026-11-05 seek"瞬卡"修复）】GOP 250 帧（CrabRave 实测
    // 关键帧间隔 8.3s）下，seek 目标平均落在 GOP 深处——BACKWARD 落关键帧
    // 后顺序补齐（实测 101 帧 / 563ms，RTX 3050Ti 1080p cuda）：补齐期间
    // 渲染端停在旧帧，用户感知为拖播放头后"顿 ~0.5s 才动"。现改为：
    //   ① seekTo 解出关键帧后【立即复位抑制并发布】——渲染端先显示
    //      GOP 头画面（内容比目标旧 ≤ 一个 GOP，但**立即**有画面）；
    //   ② 再置抑制进入补齐循环——中间帧不发布（不闪快进）；
    //   ③ 到达目标帧统一发布——画面切到精确位置。
    // 视觉：拖动后"瞬间出帧（内容略旧）→ 数百 ms 内追到目标"，与
    // mpv/专业播放器的 seek 体验一致。HAP（全 I 帧）补齐 0 帧，两帧
    // 实为同一帧，行为不变。
    // 【探针】稳态播放不应进入本分支——进入即记录跳差/补齐量/耗时，
    // 区分两类根因：一次性大跳差 = 时钟/播放头跳变（重锚/纠偏 seek）；
    // 持续中等跳差 = 解码追不上实时（差值随时间放大 → 恶性循环）。
    if (g_probe_on) {
        g_prod_seek.fetch_add(1, std::memory_order_relaxed);
        // 【进入即打】seekTo 分支的完整进入状态——跳差/旧帧/原值三项
        // 齐全才能判定"为何缓存命中/前向小步没拦住"（200ms 节流）。
        static std::atomic<std::int64_t> s_enter_last_ms{0};
        const std::int64_t now_ms0 = probeNowMs();
        std::int64_t prev_ms0 = s_enter_last_ms.load(std::memory_order_relaxed);
        if (now_ms0 - prev_ms0 >= 200 &&
            s_enter_last_ms.compare_exchange_strong(prev_ms0, now_ms0)) {
            std::fprintf(stderr,
                         "probe: ->seekTo enter: tid=%zu media_us=%lld pts=%lld "
                         "jump=%lldus has_frame=%d span=%lldus\n",
                         probeTid(),
                         static_cast<long long>(media_us),
                         static_cast<long long>(frame_pts_us_),
                         static_cast<long long>(media_us - frame_pts_us_),
                         has_frame_ ? 1 : 0,
                         static_cast<long long>(frame_span_us_));
            std::fflush(stderr);
        }
    }
    const std::int64_t probe_seek_t0 = g_probe_on ? probeNowMs() : 0;
    const bool probe_had_frame = has_frame_;
    const std::int64_t probe_old_pts = frame_pts_us_;
    suppress_publish_ = true;
    if (!seekTo(media_us)) { // seek 失败：有帧则续用旧帧
        suppress_publish_ = false;
        return has_frame_;
    }
    if (has_frame_) {
        // ① 关键帧先行发布：复位抑制 → 转换+发布 GOP 头帧（渲染端立即
        // 可见）；再置抑制保护后续补齐循环的中间帧。
        suppress_publish_ = false;
        publishCurrentFrame(); // 关键帧先行发布（域分发）
        suppress_publish_ = true;
    }
    std::int64_t probe_seek_frames = 0; // 探针：seek 后补齐帧数
    while (has_frame_ && frame_pts_us_ + frame_span_us_ <= media_us) {
        if (!decodeNext()) break;
        ++probe_seek_frames;
    }
    suppress_publish_ = false;
    if (g_probe_on) {
        // 单次详打（200ms 节流）：跳差与补齐规模直接判定恶性循环形态
        static std::atomic<std::int64_t> s_last_ms{0};
        const std::int64_t now = probeNowMs();
        std::int64_t prev = s_last_ms.load(std::memory_order_relaxed);
        if (now - prev >= 200 && s_last_ms.compare_exchange_strong(prev, now)) {
            const std::int64_t diff =
                probe_had_frame ? media_us - probe_old_pts : 0;
            std::fprintf(stderr,
                         "probe: seekTo: jump=%+lldms catch-up=%lld frames "
                         "took=%lldms (media=%lldms pts=%s)\n",
                         static_cast<long long>(probe_had_frame
                                                    ? diff / 1000
                                                    : 0),
                         static_cast<long long>(probe_seek_frames),
                         static_cast<long long>(now - probe_seek_t0),
                         static_cast<long long>(media_us),
                         probe_had_frame ? "有旧帧" : "无帧(首次)");
            std::fflush(stderr);
        }
        probeSummaryTick();
    }
    if (has_frame_) publishCurrentFrame(); // 目标帧补发布（域分发）
    return has_frame_;
}

// ---------------------------------------------------------------------------
// seekTo —— 回退到 target_us 前最近关键帧并冲洗解码器
// ---------------------------------------------------------------------------
bool FfmpegMediaSource::seekTo(std::int64_t target_us) {
    if (!fmt_ || (!codec_ && !hap_active_)) return false;
    const AVRational tb{tb_num_, tb_den_};

    // 素材内部时间 → 流时间戳（补媒体起点偏移）
    const std::int64_t target_ts =
        start_pts_ + av_rescale_q(target_us, AVRational{1, AV_TIME_BASE}, tb);

    // 【fail-safe】记住旧帧有效性：seek 冲洗后若解不出新帧（单帧媒体
    // 尾部 seek / 目标超尾 EOF），恢复旧帧停留而非黑屏——rgba_ 缓冲
    // 未被破坏，恢复标志即可让 produce 继续返回最后一帧。
    const bool had_frame = has_frame_;
    // 【清池备份 2026-12-02 满速前瞻】跳转后旧位置帧全部作废：深库存下
    // 残留帧（pts > 新目标）会虚假垫高水位线判定（ringCountAfter 把
    // 残留计入"领先库存"→ 追帧停滞 → 新位置库存永远建不起来）。清池
    // 后环形只含新位置帧；fail-safe 恢复分支用备份快照回填。
    const auto recovery_frame = published_.load(std::memory_order_acquire);

    // AVSEEK_FLAG_BACKWARD：落到 <= target 的最近关键帧——
    // 保证后续 B/P 帧的参考链完整（向前 seek 会解出花屏）
    if (av_seek_frame(fmt_, stream_index_, target_ts, AVSEEK_FLAG_BACKWARD) < 0)
        return false; // seek 本身失败：旧帧未动，produce 层续用
    // 冲洗解码器内部缓冲（丢弃 seek 点前的旧参考帧/缓存帧）
    // HAP 直传无解码器内部状态（包即帧），跳过冲洗
    if (codec_) avcodec_flush_buffers(codec_);
    // HAP 并行在途帧同步作废（≤N 帧 ≤26ms；drain 后提交序继续单调，
    // 读尾标志复位——新位置重新读包。串行路径空池直返）
    syncDrainHapInflight();
    hap_read_eof_ = false;
    flushed_   = false;     // 重开输入流：flush 标志复位
    at_eof_    = false;     // 新位置重新解码：EOF 状态作废
    has_frame_ = false;     // 旧帧作废（解出新帧前 frameView 不可用）
    // 【跳转清池 2026-12-02】旧位置帧全部作废（残留污染水位线，见上）；
    // 清池到关键帧发布的空窗 <1ms（本函数同步链内），渲染端至多露底色
    // 1 拍，与拖播放头的跳变预期一致。
    clearPublished();
    // 【无 PTS 流基准】记录 seek 目标：无 PTS 流解出的帧没有可靠时间戳，
    // 首帧（convertToRgba 中 has_frame_==false 分支）以 target 建立
    // 递推起点（BACKWARD 关键帧 ≤ target，误差 ≤ 一个 GOP），后续帧
    // 顺延。若不记录而强设 0，播放中段 seek 后递推从 0 追 target——
    // 解码量失控且内容错帧。
    seek_base_us_  = target_us;
    seek_pending_  = true;
    if (!decodeNext()) {    // 解不出关键帧（EOF/解码失败）
        has_frame_ = had_frame; // fail-safe：恢复旧帧停留（不黑屏）
        // 环形已清：回填旧帧快照（零拷贝，shared_ptr 保活）——渲染端
        // frameViewAt 继续画旧帧（停留语义），不黑屏
        if (has_frame_ && recovery_frame)
            publishSnapshot(recovery_frame);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// maybePrefetchAhead —— 满速前瞻水位线追帧（2026-12-02 解耦架构阶段 1）
//
// produce 缓存命中拍（本拍零解码）里把环形库存追到水位线：环形里
// "领先渲染目标"的帧数（pts > last_target_us_）< ring_size_−2 时顺序
// 解码补足，每拍 ≤kPrefetchBeatBudget 帧封顶。快机（解码 1~4ms/帧，
// Hap5 直传常态）1~2 拍攒满深库存 → 之后 produce 恒短路、解码线程零
// 负载；解码耗时波动被池深吸收（66~100ms 突发容忍@60fps），不再传导
// 为画面陈旧度波动（顿挫感治本，方案文档：视频播放解耦架构 2026-12-02）。
//
// 【水位线语义（取代旧"领先 ≤2 帧"边界）】
//  * 满库停：领先达 ring_size_−2（默认 6 槽 → 领先 ≤4 帧）即停——
//    暂停/慢速消费时解码自动归零（旧行为每命中拍仍预取 1 帧空转）；
//  * 环形按"覆盖最旧 pts"维护（publishSnapshot），覆盖帧（pts ≤ target
//    的最大 pts 帧）恒在窗口中部不被挤出——水位线只管领先侧，覆盖帧
//    安全由覆盖策略保证，两判据解耦；
//  * 每拍预算 kPrefetchBeatBudget=2 帧封顶：临界吞吐素材（解码 ≈ 实时）
//    单拍最多让路 2 帧（33ms@60fps 拍），弱机退化平滑，不会比旧行为
//    （每拍 1 帧）激进一倍以上；
//  * VFR 稳健：按帧数判定（非平均 span）——VFR 帧差可远小于平均
//    span（2026-11-30 两轮实测教训），帧数水位线天然免疫。
//
// 节流设计：仅缓存命中拍追帧（前向补齐/seek 拍已花掉解码预算，不再
// 追加）；suppress_publish_ 置位期间不追（补齐循环"不闪快进"抑制优先）。
// EOF/解码失败静默停：播尾停留语义不受影响。
// ---------------------------------------------------------------------------
void FfmpegMediaSource::maybePrefetchAhead() {
    if (!frameAddressingEnabled()) return; // 旧行为回退：预取一并关闭
    if (suppress_publish_ || at_eof_ || !has_frame_) return;
    if (single_frame_media_) return;          // 单图无时间轴，环形无意义
    // （prepare 状态检查省略：仅 produce 命中拍调用，入口已查 fmt_/codec_）
    constexpr int kPrefetchBeatBudget = 2; // 每拍追帧上限（弱机让路）
    for (int budget = 0; budget < kPrefetchBeatBudget; ++budget) {
        // 水位线：领先帧数（环形 pts > 目标的帧数）达 ring_size_−2 即停
        if (ringCountAfter(last_target_us_) >= prefetch_watermark()) break;
        if (!decodeNext()) break; // 顺序解下一帧并发布（EOF/失败静默）
    }
}

// ---------------------------------------------------------------------------
// decodeNext —— 解码下一帧并转 RGBA；false = 流结束或解码失败
// ---------------------------------------------------------------------------
bool FfmpegMediaSource::decodeNext() {
    // ---- HAP DXT 直传分支（2026-11-17 阶段1）--------------------------------
    // HAP 全 I 帧：av_read_frame 的包即一帧 HAP 比特流，HapDecode() 直接
    // 产出裸 DXT 块——无解码器 EAGAIN/drain 状态机，无 avcodec_open2 上下文。
    // 时间戳语义与 convertToRgba 同源（packet pts → 素材内部 us，扣媒体
    // 起点；无 PTS 退化递推：seek 后首帧锚 seek_base_us_，其余按帧时长顺延）。
    // 发布走 publishDxtFrame（拷贝语义，保留 dxt_ 供 produce 补发布重发）；
    // suppress_publish_ 期间只推进时间轴不发布（与前向补齐"不闪快进"一致）。
    // 【帧级并行 2026-12-01】多 worker 在位时走并行路径（读包提交 + 按序
    // 收集，单帧解码耗时被流水线藏掉）；N≤1 / 单图素材回退串行逐字路径。
    if (hap_active_) {
        if (hap_pool_.empty() || single_frame_media_) return decodeNextHapSerial();
        return decodeNextHapParallel();
    }

    while (true) {
        // ① 先尝试取帧（多数调用直接命中：解码器已有产出）
        int ret = avcodec_receive_frame(codec_, frame_);
        if (ret == 0) {
            if (!convertToRgba()) return false; // 像素转换失败：按解码失败处理
            ++decoded_count_;
            hw_fail_streak_ = 0; // 成功一帧：自愈计数清零（2026-11-20）
            return true;
        }
        if (ret == AVERROR_EOF) {           // 已 drain 完毕：流尾
            at_eof_ = true;                 // produce 据此扩展缓存命中区间
            return false;
        }
        if (ret != AVERROR(EAGAIN)) {       // 真实解码错误
            char err[128];
            av_strerror(ret, err, sizeof(err));
            std::fprintf(stderr, "media: decode error (%d %s) fmt=%d %dx%d\n",
                         ret, err, frame_->format, width_, height_);
            // 硬解生效期间的真实解码错误计入自愈计数（持续失败=硬解环境
            // 坏，达阈值自动降级软解重建——2026-11-20）
            handleHwFailure("解码错误");
            return false;
        }

        // ② EAGAIN：解码器需要更多输入
        if (av_read_frame(fmt_, pkt_) < 0) {
            // 输入读完：发送空 packet 进入 drain 模式，收尾解码器内部余帧
            if (!flushed_) {
                flushed_ = true;
                avcodec_send_packet(codec_, nullptr);
                continue;
            }
            at_eof_ = true; // 已 flush 且无余帧：确认 EOF（流尾停留）
            return false;
        }
        // 非视频流的包（音频/字幕等）直接跳过
        if (pkt_->stream_index != stream_index_) {
            av_packet_unref(pkt_);
            continue;
        }
        ret = avcodec_send_packet(codec_, pkt_);
        av_packet_unref(pkt_); // 引用计数归零（packet 数据归 FFmpeg 内部所有）
        if (ret < 0 && ret != AVERROR(EAGAIN)) {
            // 真实喂包错误（硬解坏流/解码器状态坏）：计入自愈计数
            handleHwFailure("喂包错误");
            return false;
        }
        // EAGAIN 属正常背压：回到 ① 先收帧再喂数
    }
}

// ---------------------------------------------------------------------------
// HAP DXT 直传（2026-11-17 阶段1）—— HapDecode 出裸 DXT 块 + 发布
// ---------------------------------------------------------------------------

// 开关：MS_DXT_PASSTHROUGH=0 关闭（默认开启）。进程级缓存——所有源实例
// 同策略；部署端零配置启用，异常时设环境变量回退既有 avcodec 全解压路径。
bool FfmpegMediaSource::dxtPassthroughEnabled() {
#ifdef __ANDROID__
    // GLES 3.1 无 S3TC/DXT 压缩纹理：直传的 DXT 帧渲染端只能 CPU 解码再上传，
    // 直传毫无收益还多一次拷贝——解码端直接禁用（渲染端 dxt_dead_ 运行时探测为双保险）。
    return false;
#else
    static const bool enabled = [] {
        const char* env = std::getenv("MS_DXT_PASSTHROUGH");
        return !(env != nullptr && std::strcmp(env, "0") == 0);
    }();
    return enabled;
#endif
}

// 串行同步执行全部 chunk（HapDecode 回调；阶段 0 实测：多线程 chunk 收益
// 有限，先串行——1080p 0.8~0.9ms/帧已远低于 60fps 帧预算 16.7ms；阶段 3
// 如需再挂线程池）。文件内 static：第三方 typedef 不入公共头。
static void hapSyncDecodeCallback(HapDecodeWorkFunction fn, void* p,
                                  unsigned int count, void* /*info*/) {
    for (unsigned int i = 0; i < count; ++i) fn(p, i);
}

// 当前 packet（HAP 帧比特流）→ 裸 DXT 块（写入 dxt_ 工作缓冲，记录格式/行距）
bool FfmpegMediaSource::hapDecodePacket() {
    // 缓冲就绪判定用 dxt_max_bytes_（prepare HAP 分支分配的真实容量标志）
    // 而非 dxt_.empty()——后者在 resize(used) 后语义变为"无数据"，会误拒
    if (pkt_ == nullptr || pkt_->data == nullptr || dxt_max_bytes_ == 0)
        return false;
    unsigned long used = 0;
    unsigned int  tex  = 0;
    // 纹理索引恒 0：单纹理 Hap1/Hap5/HapY；HapM 双纹理留待阶段 3（本批
    // 素材库无 HapM，texture count 实测均 1）
    const unsigned int rc = HapDecode(pkt_->data,
                                      static_cast<unsigned long>(pkt_->size),
                                      0, hapSyncDecodeCallback, nullptr,
                                      dxt_.data(),
                                      static_cast<unsigned long>(dxt_max_bytes_),
                                      &used, &tex);
    if (rc != HapResult_No_Error) {
        std::fprintf(stderr, "media: HapDecode failed (rc=%u size=%d)\n",
                     rc, pkt_->size);
        return false;
    }
    dxt_format_ = tex;
    // 压缩块行距：块列数 × 每块字节（DXT1 8B，其余 DXT5 系 16B）。
    // resize 到实际长度：发布拷贝按实际块数（容量不变，复用缓冲）
    const std::size_t bytes_per_block =
        (tex == static_cast<unsigned int>(HapTextureFormat_RGB_DXT1)) ? 8 : 16;
    dxt_stride_ = static_cast<std::uint32_t>(
        static_cast<std::size_t>((width_ + 3) / 4) * bytes_per_block);
    dxt_.resize(used);
    return true;
}

// 当前帧补发布（域分发；调用点=produce/seekTo 的抑制期外重发布）
bool FfmpegMediaSource::publishCurrentFrame() {
    if (hap_active_) { publishDxtFrame(); return true; }
    return convertToRgba();
}

// 当前 HAP 帧发布到槽（拷贝语义：dxt_ 保留在源侧，produce 补发布可重发）
void FfmpegMediaSource::publishDxtFrame() {
    auto pf = std::make_shared<PublishedFrame>();
    pf->domain     = FrameDomain::CpuDxt;
    pf->dxt        = dxt_; // vector 拷贝（~0.3-1.6MB，<0.3ms，远低于 sws 代价）
    pf->width      = width_;
    pf->height     = height_;
    pf->stride     = dxt_stride_;
    pf->dxt_format = dxt_format_;
    pf->pts_us     = frame_pts_us_;
    publishSnapshot(std::move(pf));
}

// ---------------------------------------------------------------------------
// HAP 帧级并行解码（2026-12-01；弱机 90fps HAP 抖动根因修复）
//
// 【根因回顾】HapDecode 单线程串行，弱机单帧 ≈11~13ms 恰卡 90fps 实时线
// （11.1ms/帧）——解码库存零冗余，单帧超时即锁进"落后 K 帧"稳态并在多
// 稳态间漂移（实测心跳 lag 台阶 16/33/10/26/17ms 乱跳 + 101ms 尖峰）。
//
// 【方案】HAP 全 I 帧帧间零依赖 → 读包线程变"提交者+收集者"，N 个 worker
// 并行解【不同的帧】（帧内仍单线程——chunk 级并行阶段 0 实测收益有限）。
// 稳态流水线：每拍提交 1 包 + 收集 1 帧，第 2 帧起收集等待≈0（在途帧
// 已解完），单帧解码耗时被流水线藏掉 → 等效吞吐 ×N。
//
// 【同步模型】任务按提交序轮转分槽（seq % N），收集严格按提交序
//（= pts 序，av_read_frame 顺序保证 HAP 无 B 帧）。在途约束
// submitted−collected < N 保证提交时目标槽必然空闲（上一任务已收集，
// worker 空闲）——无需额外互斥逻辑。seek：同步 drain 全部在途（≤N 帧
// ≤26ms）后提交序继续单调，零作废竞态。回退：MS_HAP_WORKERS=1/0 或
// 单图素材 → 既有串行路径逐字保留。
//
// 【内存】每 worker 一份 DXT 输出缓冲（1080p DXT5 ≈ 2MB）+ 包拷贝，
// N=2 合计 < 5MB。Android 不走此路径（DXT 直传被禁，hap_active_=false）。
// ---------------------------------------------------------------------------

// worker 数配置（MS_HAP_WORKERS，默认 2；=1/0 回退串行；上限 4 防呆）。
// 弱机 4 核：渲染 + 读包 + 2 worker = 4 线程恰好；3 worker 会挤压渲染线程。
// 【2026-12-02 U 系功耗墙案例】i5-8500U（4C8T 但 15W TDP）现场条纹图抖动：
// 线程数够、频率不稳——持续满载触发全核降频，渲染拍预算被侵蚀。此类机器
// 部署约定 MS_HAP_WORKERS=1（配合 worker 降优先级，见 hapWorkerLoop）。
static int hapWorkersConfig() {
    static const int n = [] {
        const char* e = std::getenv("MS_HAP_WORKERS");
        if (!e || !*e) return 2;
        const int v = std::atoi(e);
        if (v <= 1) return 1; // 1/0/负值 = 串行回退
        return v > 4 ? 4 : v;
    }();
    return n;
}

// 旧串行路径（decodeNext 原 HAP 分支逐字保留；N≤1 / 单图素材回退用）
bool FfmpegMediaSource::decodeNextHapSerial() {
    while (true) {
        if (av_read_frame(fmt_, pkt_) < 0) {
            at_eof_ = true; // 流尾（produce 据此扩展缓存命中区间）
            return false;
        }
        // 非视频流的包（音轨等）直接跳过
        if (pkt_->stream_index != stream_index_) {
            av_packet_unref(pkt_);
            continue;
        }
        const std::int64_t pkt_ts = pkt_->pts; // unref 前取（数据归 FFmpeg）
        const bool ok = hapDecodePacket();
        av_packet_unref(pkt_);
        if (!ok) return false;

        // 帧时间戳（流时间基 → 素材内部 us；同 convertToRgba 语义）
        const AVRational tb{tb_num_, tb_den_};
        if (pkt_ts != AV_NOPTS_VALUE && tb.den > 0) {
            frame_pts_us_ =
                av_rescale_q(pkt_ts, tb, AVRational{1, AV_TIME_BASE}) -
                av_rescale_q(start_pts_, tb, AVRational{1, AV_TIME_BASE});
            seek_pending_ = false;
        } else {
            frame_pts_us_ = has_frame_ ? frame_pts_us_ + frame_span_us_
                                       : (seek_pending_ ? seek_base_us_ : 0);
            seek_pending_ = false;
        }
        has_frame_ = true;
        ++decoded_count_;
        if (!suppress_publish_) publishDxtFrame();
        return true;
    }
}

// worker 主循环：等任务 → HapDecode（槽内缓冲，无共享状态）→ 置完成。
// HapDecode 纯函数（输入 pkt、输出各自 dxt、回调为文件内 static 纯函数），
// 多线程各自调用安全（Vidvox 库无全局状态）。
// 【2026-12-01 死锁修复】等待全链原子轮询（原 CV 谓词 wait 在 dump 取证中
// 实锤可卡死于 SleepConditionVariableSRW 的 relock 阶段）；HapSlot 已删 cv。
// worker 自降调度优先级（2026-12-02 U 系功耗墙治理）：解码是吞吐型路径
// （done 后由渲染线程按序收集，产出节奏由渲染拍决定），把 CPU 让给渲染/
// 音频线程可降低弱机降频场景下的呈现拍抖动；BELOW_NORMAL 仍高于 IDLE，
// 吞吐量不受实质影响。
static void hapLowerSelfPriority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    // 非 Windows 目标（Android 不走 HAP-DXT 路径；Linux 若启用可补 nice(1)）
}

void FfmpegMediaSource::hapWorkerLoop(HapSlot& s) {
    static const bool s_dbg = std::getenv("MS_CANVAS_DBG") != nullptr;
    hapLowerSelfPriority();
    if (s_dbg) std::fprintf(stderr, "hap-wkr: start slot=%p tid=%zu\n",
                            (const void*)&s, probeTid());
    for (;;) {
        // 等任务/停机：原子轮询 1ms（替代 CV wait）
        while (!s.quit.load(std::memory_order_acquire) &&
               !s.has_job.load(std::memory_order_acquire))
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (s.quit.load(std::memory_order_acquire)) {
            if (s_dbg) std::fprintf(stderr, "hap-wkr: exit tid=%zu\n",
                                    probeTid());
            return;
        }
        const std::uint64_t my_seq = s.seq.load(std::memory_order_acquire);
        s.has_job.store(false, std::memory_order_relaxed); // 取走任务（提交方
        s.done.store(false,   std::memory_order_relaxed);  //  看到空闲才可再
                                                           //  提交——在途约
                                                           //  束下天然保证）
        // HapDecode 独占本槽 pkt/dxt（无锁：在途约束 submitted−collected<N
        // 且本帧未收集 → 解码期间 submit 不会触碰本槽；见文件头同步模型）
        unsigned long used = 0;
        unsigned int  tex  = 0;
        bool ok = false;
        if (s.dxt_cap > 0 && !s.pkt.empty()) {
            const unsigned int rc = HapDecode(s.pkt.data(),
                                              static_cast<unsigned long>(s.pkt.size()),
                                              0, hapSyncDecodeCallback, nullptr,
                                              s.dxt.data(),
                                              static_cast<unsigned long>(s.dxt_cap),
                                              &used, &tex);
            if (rc == HapResult_No_Error) {
                ok = true;
                s.dxt_format = tex;
                const std::size_t bytes_per_block =
                    (tex == static_cast<unsigned int>(HapTextureFormat_RGB_DXT1))
                        ? 8 : 16;
                s.dxt_stride = static_cast<std::uint32_t>(
                    static_cast<std::size_t>((width_ + 3) / 4) * bytes_per_block);
                s.dxt.resize(used);
            } else {
                std::fprintf(stderr,
                             "media: HapDecode failed (worker rc=%u size=%zu)\n",
                             rc, s.pkt.size());
            }
        }
        {   // 结果元数据短锁写（collect 侧同锁读）；dxt 缓冲写入已在上方
            // 完成（本 worker 独占，done 的 release 保证对其后 acquire 可见）
            std::lock_guard<std::mutex> lk(s.mu);
            s.ok = ok;
        }
        // done 最后置位（release，锁外）：collect 轮询 acquire 读到 true 时
        // 本帧全部结果（含 dxt 数据）必已可见——唤醒信号与数据解耦。
        s.done.store(true, std::memory_order_release);
    }
}

// prepare HAP 分支末尾启动 worker 池（hap_active_ 且 MS_HAP_WORKERS>1）
void FfmpegMediaSource::startHapWorkers() {
    hap_workers_ = hapWorkersConfig();
    if (hap_workers_ <= 1 || dxt_max_bytes_ == 0) { hap_workers_ = 0; return; }
    for (int i = 0; i < hap_workers_; ++i) {
        auto s = std::make_unique<HapSlot>();
        s->dxt.assign(dxt_max_bytes_, 0); // 独立输出缓冲（容量=16B/块上限）
        s->dxt_cap = dxt_max_bytes_;
        hap_pool_.push_back(std::move(s));
    }
    // unique_ptr 指针对象稳定（vector 扩容 move 指针不动 pointee）
    for (auto& s : hap_pool_)
        hap_threads_.emplace_back(&FfmpegMediaSource::hapWorkerLoop, this,
                                  std::ref(*s));
    std::fprintf(stderr, "media: HAP frame-parallel decode: %d workers\n", hap_workers_);
}

// release/析构停机（quit + join；幂等——空池直接返回）。
// 【2026-12-01】quit 改原子置位（worker 轮询读取，无需锁无需 notify）。
void FfmpegMediaSource::stopHapWorkers() {
    if (hap_pool_.empty()) return;
    static const bool s_dbg = std::getenv("MS_CANVAS_DBG") != nullptr;
    if (s_dbg)
        std::fprintf(stderr, "media: stopHapWorkers this=%p tid=%zu "
                             "(submitted=%llu collected=%llu)\n",
                     (const void*)this, probeTid(),
                     (unsigned long long)hap_submitted_,
                     (unsigned long long)hap_collected_);
    for (auto& s : hap_pool_)
        s->quit.store(true, std::memory_order_release);
    for (auto& t : hap_threads_) t.join();
    hap_threads_.clear();
    hap_pool_.clear();
    hap_submitted_ = hap_collected_ = 0;
    hap_read_eof_ = false;
    hap_workers_  = 0;
}

// seek 前同步 drain：等全部在途完成并作废（不发布）。
// 代价 ≤N 帧 ≤26ms——seek 本就是重操作（av_seek_frame + 重读包），换取
// 零作废竞态：drain 后 collected_==submitted_，后续提交序继续单调。
// 【2026-12-01 死锁修复】等待改原子轮询（对 CV/SRW 锁状态异常免疫）。
void FfmpegMediaSource::syncDrainHapInflight() {
    if (hap_pool_.empty()) return;
    for (std::uint64_t k = hap_collected_; k < hap_submitted_; ++k) {
        HapSlot& s = *hap_pool_[k % hap_pool_.size()];
        // 完成即弃（seq 凭据防串槽；drain 期间本线程不提交，无覆盖竞态）
        while (!s.done.load(std::memory_order_acquire) ||
               s.seq.load(std::memory_order_acquire) != k)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    hap_collected_ = hap_submitted_; // 全部作废
}

// 提交当前 pkt_（解码线程；在途约束保证目标槽空闲）。pts 已换算。
// has_job 锁外最后置位（release）：worker acquire 读到 true 时槽内任务
// 数据（pkt/pts/seq）必已完整——唤醒信号与数据写入解耦（同 done 语义）。
void FfmpegMediaSource::submitHapPacket(std::int64_t pts_us) {
    HapSlot& s = *hap_pool_[hap_submitted_ % hap_pool_.size()];
    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.pkt.assign(pkt_->data, pkt_->data + pkt_->size); // 比特流拷贝
        s.pts_us = pts_us;
        s.seq.store(hap_submitted_, std::memory_order_relaxed);
        s.ok     = false;
        s.done.store(false, std::memory_order_relaxed);
    }
    s.has_job.store(true, std::memory_order_release);
    ++hap_submitted_;
}

// 按序收集 hap_collected_ 序号帧：等目标槽 done → 拷入 dxt_ 主缓冲
// （保持 publishDxtFrame 从 dxt_ 发布 + "补发布重发"常驻语义零变化）。
// 【2026-12-01 死锁修复】等待改原子轮询 1ms：原 CV wait_for 在全内存 dump
// 取证中实锤卡死于 SleepConditionVariableSRW 内部 relock（槽 SRW 锁状态卡
// locked|waking 无主 → 与 worker 同队列永久睡眠）。轮询侧零锁零 CV，对丢
// 通知与锁状态异常双免疫；临界区仅"结果拷贝"一段短锁。稳态流水线下第 2
// 帧起 done 已置（首轮循环即命中），等待≈0，轮询零开销。
bool FfmpegMediaSource::collectHapFrame() {
    HapSlot& s = *hap_pool_[hap_collected_ % hap_pool_.size()];
    const std::uint64_t expect = hap_collected_;
    // 原子轮询（替代 wait_for）：对任何丢通知/锁异常免疫；≥300ms 未完成
    // 周期打印槽状态（异常路径稀疏打印，无门控——死锁取证需要）。
    const auto is_ready = [&] {
        return s.done.load(std::memory_order_acquire) &&
               s.seq.load(std::memory_order_acquire) == expect;
    };
    for (int waited = 0; !s.quit.load(std::memory_order_acquire) && !is_ready();) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        waited += 1;
        if (waited >= 300 && waited % 500 == 0)
            std::fprintf(stderr,
                         "hap-par: collect stalled %dms expect=%llu slot=%p "
                         "this=%p slot-done=%d slot-seq=%llu has_job=%d quit=%d\n",
                         waited, (unsigned long long)expect,
                         (const void*)&s, (const void*)this,
                         s.done.load() ? 1 : 0, (unsigned long long)s.seq.load(),
                         s.has_job.load() ? 1 : 0, s.quit.load() ? 1 : 0);
    }
    if (s.quit.load(std::memory_order_acquire)) return false; // 停机（作废帧）
    bool ok = false;
    {
        std::lock_guard<std::mutex> lk(s.mu); // 短锁：仅标量快照
        ok = s.ok;
        if (s.ok) {
            dxt_format_  = s.dxt_format;
            dxt_stride_  = s.dxt_stride;
            frame_pts_us_ = s.pts_us;
            seek_pending_ = false;
            has_frame_    = true;
        }
    }
    if (ok)
        dxt_ = s.dxt; // 【锁外拷贝】done 的 release/acquire 已建立
                      // happens-before（worker 写完 dxt 才置 done）；本线程
                      // collect 返回前不会提交新任务到本槽（提交序=收集序
                      // 单线程推进）→ 锁外无并发写者。锁内拷 1.6MB 曾把
                      // 临界区拖到 ~0.3ms（与 worker 取任务的锁竞争无谓
                      // 放大，移出后锁仅护标量）。
    ++hap_collected_;
    return ok; // 失败语义与串行路径一致（decodeNext false → produce 处理）
}

// 并行路径：填流水线（读包领先解码）→ 按序收集一帧 → 发布（语义同串行）
bool FfmpegMediaSource::decodeNextHapParallel() {
    try {
        return decodeNextHapParallelInner();
    } catch (...) {
        // 【临时诊断 2026-12-01】并行路径异常边界：上层任务包装会吞异常，
        // 线程消失/视频链停摆的现场必须在此显式记录
        std::fprintf(stderr, "hap-par: !!! exception escaped tid=%zu "
                             "(submitted=%llu collected=%llu)\n",
                     probeTid(), (unsigned long long)hap_submitted_,
                     (unsigned long long)hap_collected_);
        std::fflush(stderr);
        throw;
    }
}

bool FfmpegMediaSource::decodeNextHapParallelInner() {
    static const bool s_dbg = std::getenv("MS_CANVAS_DBG") != nullptr;
    const auto t0 = s_dbg ? probeNowMs() : 0;
    // ① 提交：在途未满且未读尾 → 读包换算 pts 提交（非视频流包跳过）
    while (!hap_read_eof_ &&
           hap_submitted_ - hap_collected_ < hap_pool_.size()) {
        if (av_read_frame(fmt_, pkt_) < 0) {
            hap_read_eof_ = true; // 读尾；等在途清空后置 at_eof_
            break;
        }
        if (pkt_->stream_index != stream_index_) {
            av_packet_unref(pkt_);
            continue;
        }
        // pts 提交侧换算（同串行语义：有 PTS 精确换算；无 PTS 递推——
        // seek 后首帧锚 seek_base_us_，其余按帧时长顺延）
        std::int64_t pts = 0;
        const AVRational tb{tb_num_, tb_den_};
        const std::int64_t pkt_ts = pkt_->pts; // unref 前取
        if (pkt_ts != AV_NOPTS_VALUE && tb.den > 0) {
            pts = av_rescale_q(pkt_ts, tb, AVRational{1, AV_TIME_BASE}) -
                  av_rescale_q(start_pts_, tb, AVRational{1, AV_TIME_BASE});
        } else if (seek_pending_) {
            pts = seek_base_us_;
        } else if (hap_submitted_ > 0) {
            pts = hap_last_submit_pts_ + frame_span_us_;
        }
        hap_last_submit_pts_ = pts;
        submitHapPacket(pts);
        av_packet_unref(pkt_);
    }
    // ② 读尾且在途清空：确认流尾（produce 据此扩展缓存命中区间）
    if (hap_read_eof_ && hap_collected_ == hap_submitted_) {
        at_eof_ = true;
        return false;
    }
    // ③ 按序收集下一帧（提交序 = pts 序；等待 = 流水线深度内的并行时间）
    if (!collectHapFrame()) {
        if (s_dbg)
            std::fprintf(stderr, "hap-par: collect FAIL seq=%llu (%lldms)\n",
                         (unsigned long long)hap_collected_,
                         (long long)(probeNowMs() - t0));
        return false;
    }
    if (s_dbg && hap_collected_ % 90 == 0)
        std::fprintf(stderr, "hap-par: collect seq=%llu pts=%.3fs (%lldms)\n",
                     (unsigned long long)hap_collected_,
                     frame_pts_us_ / 1e6, (long long)(probeNowMs() - t0));
    ++decoded_count_;
    if (!suppress_publish_) publishDxtFrame();
    return true;
}

// ---------------------------------------------------------------------------
// convertToRgba —— 解码原始帧 → RGBA 缓冲（sws_scale 按需重建转换器）
// \return false = 转换器创建/像素转换失败（当前帧不可用，调用方按失败处理）
// ---------------------------------------------------------------------------
bool FfmpegMediaSource::convertToRgba() {
    // ---- 【发布抑制分支（2026-11-05 暂停"快放"修复）】-------------------
    // produce 补齐循环期间（suppress_publish_ 置位）：只推进时间轴
    // （PTS 递推/has_frame_，与下方常规路径同式），跳过 GPU clone、
    // 硬解下载、sws_scale 与发布槽 store——渲染端停在旧帧，不会看到
    // 逐帧"快进"的中间帧；循环结束后调用方对目标帧再次调用本函数
    // （标志已复位）完成转换+发布。frame_ 的解码属性在所有路径下均
    // 有效（是解码器原始输出帧），属性读取无需像素转换参与。
    if (suppress_publish_) {
        std::int64_t ts = frame_->best_effort_timestamp;
        if (ts == AV_NOPTS_VALUE) ts = frame_->pts;
        const AVRational tb{tb_num_, tb_den_};
        if (ts != AV_NOPTS_VALUE && tb.den > 0) {
            frame_pts_us_ =
                av_rescale_q(ts, tb, AVRational{1, AV_TIME_BASE}) -
                av_rescale_q(start_pts_, tb, AVRational{1, AV_TIME_BASE});
            seek_pending_ = false;
        } else {
            frame_pts_us_ = has_frame_ ? frame_pts_us_ + frame_span_us_
                                       : (seek_pending_ ? seek_base_us_ : 0);
            seek_pending_ = false;
        }
        has_frame_ = true;
        return true;
    }

    // ---- 【③阶段 GPU 帧交付】协商开启 + CUDA 硬解生效 → 原生 NV12 发布 --
    // 条件逐项（全部满足才跳过下载，任一不满足走既有下载路径）：
    //   * hw_active_ && CUDA 后端 && 帧确为硬件帧容器；
    //   * gpu_delivery 请求开启 && 协商旗标存在且为 true（GL 后端 interop
    //     探测失败时会把它翻成 false → 本分支自动旁路，无人工干预回退）。
    // 发布方式：av_frame_clone（硬件帧引用 +1，像素零拷贝）进 shared_ptr
    // 快照——渲染端 draw 期间引用计数 ≥ 1，解码器不会复用该表面；
    // 快照释构时 av_frame_free 归还引用。此路径下 sws/rgba_ 全部旁路
    // （零 CPU 像素工作），NV12→RGB 转换在 GL 着色器完成。
    if (hw_active_ && hw_type_ == HwAccelType::Cuda &&
        frame_->format == hw_pix_fmt_ && hw_cfg_.gpu_delivery &&
        hw_cfg_.gpu_delivery_ok &&
        hw_cfg_.gpu_delivery_ok->load(std::memory_order_relaxed)) {
        const int w = frame_->width;
        const int h = frame_->height;
        if (w > 0 && h > 0) {
            // 帧时间戳（与下方 CPU 路径同一套语义：best_effort 优先）
            std::int64_t ts = frame_->best_effort_timestamp;
            if (ts == AV_NOPTS_VALUE) ts = frame_->pts;
            const AVRational tb{tb_num_, tb_den_};
            if (ts != AV_NOPTS_VALUE && tb.den > 0) {
                frame_pts_us_ =
                    av_rescale_q(ts, tb, AVRational{1, AV_TIME_BASE}) -
                    av_rescale_q(start_pts_, tb, AVRational{1, AV_TIME_BASE});
                seek_pending_ = false;
            } else {
                frame_pts_us_ = has_frame_ ? frame_pts_us_ + frame_span_us_
                                           : (seek_pending_ ? seek_base_us_ : 0);
                seek_pending_ = false;
            }

            auto pf = std::make_shared<PublishedFrame>();
            pf->domain  = FrameDomain::GpuCudaNv12;
            pf->width   = w;
            pf->height  = h;
            pf->stride  = static_cast<std::uint32_t>(frame_->linesize[0]);
            pf->pts_us  = frame_pts_us_;
            // AVFrame 引用持有者：clone（引用 +1）+ 自定义释放器
            pf->native = std::shared_ptr<const void>(
                av_frame_clone(frame_),
                [](const void* p) {
                    // const_cast 安全：释构只做引用释放，无内容写入
                    AVFrame* f = const_cast<AVFrame*>(
                        static_cast<const AVFrame*>(p));
                    if (f != nullptr) av_frame_free(&f);
                });
            if (!pf->native) {
                std::fprintf(stderr, "media: GPU frame ref clone failed (frame dropped)\n");
                return false;
            }
            has_frame_ = true;
            // decoded_count_ 由 decodeNext 统一累加（本函数不重复计数）
            publishSnapshot(std::move(pf));
            return true;
        }
        // w/h 非法（异常流）：落到下方常规路径按失败处理
    }

    // ---- 硬解帧下载（第①阶段/③回退档）：GPU 帧容器 → 系统内存帧 ----
    // 硬解生效时 frame_->format == hw_pix_fmt_（D3D11/CUDA/... 帧容器，
    // data 指向显存），sws 无法直接消费——经 av_hwframe_transfer_data
    // 下载到 sw_frame_（NV12 等常规格式）。拷贝代价：走显卡 DMA 引擎
    // （1080p NV12 ≈ 3.1MB/帧，30fps 下 PCIe 占用 <1%，不占计算单元）；
    // 软解帧（普通内存格式）跳过本步，行为与既有实现逐位一致。
    AVFrame* src = frame_;
    if (hw_active_ && frame_->format == hw_pix_fmt_) {
        if (sw_frame_ == nullptr) sw_frame_ = av_frame_alloc(); // 复用缓冲
        av_frame_unref(sw_frame_); // 释放上一帧残留引用
        if (av_hwframe_transfer_data(sw_frame_, frame_, 0) < 0) {
            std::fprintf(stderr, "media: hw frame download failed (frame dropped)\n");
            // 下载持续失败 = 硬解环境坏（驱动/跨 GPU 总线）：计入自愈计数，
            // 达阈值自动降级软解重建——不再永久停帧（2026-11-20）
            handleHwFailure("硬解帧下载失败");
            return false; // 单帧下载失败按解码失败处理（下一帧重试）
        }
        // 【关键坑】transfer 只搬像素不搬属性——PTS/best_effort_timestamp
        // 在 sw_frame_ 上为 0，必须手动补齐，否则缓存命中区间/seek 递推
        // /发布时间戳全部失准（画面时间轴错乱）。
        sw_frame_->pts                  = frame_->pts;
        sw_frame_->best_effort_timestamp = frame_->best_effort_timestamp;
        src = sw_frame_;
    }

    const int w = src->width;
    const int h = src->height;
    if (w <= 0 || h <= 0) return false;

    // ---- 转换上下文：仅源格式/尺寸变化时重建（sws_getContext 较贵）----
    // 【发布槽 move 语义】像素缓冲随发布移交（rgba_ 每帧变空），故缓冲
    // 重建与转换器重建解耦：转换器只在真尺寸变化时重建，缓冲每帧新分配
    // （assign；发布时 move 走，旧缓冲由渲染线程的 shared_ptr 保活）。
    // 源格式动态探测：软解典型 yuv420p；硬解下载后典型 nv12——sws 对
    // 两者均有原生支持，转换逻辑无需分支。
    if (!sws_ || static_cast<std::size_t>(w) * 4 != stride_ ||
        width_ != w || height_ != h ||
        sws_src_fmt_ != static_cast<int>(src->format)) {
        sws_freeContext(sws_);
        sws_ = sws_getContext(w, h, static_cast<AVPixelFormat>(src->format),
                              w, h, AV_PIX_FMT_RGBA,
                              SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws_) {
            std::fprintf(stderr, "media: sws context create failed (fmt=%d %dx%d)\n",
                         src->format, w, h);
            return false; // 旧帧保留（has_frame_ 不动），本帧不可用
        }
        width_      = w;
        height_     = h;
        stride_     = static_cast<std::size_t>(w) * 4;
        sws_src_fmt_ = static_cast<int>(src->format); // 记录：格式变化触发重建
    }
    if (rgba_.size() != stride_ * static_cast<std::size_t>(h)) {
        rgba_.assign(stride_ * static_cast<std::size_t>(h), 0);
    }

    // 逐帧行拷贝转换（yuv420p/nv12/… → RGBA）
    std::uint8_t* dst[4]  = { rgba_.data(), nullptr, nullptr, nullptr };
    int           dls[4]  = { static_cast<int>(stride_), 0, 0, 0 };
    if (sws_scale(sws_, src->data, src->linesize, 0, h, dst, dls) < 0) {
        std::fprintf(stderr, "media: pixel convert failed (fmt=%d %dx%d)\n",
                     src->format, w, h);
        return false;
    }

    // 帧时间戳：best_effort_timestamp（容器信息推得的可靠 PTS）优先
    std::int64_t ts = src->best_effort_timestamp;
    if (ts == AV_NOPTS_VALUE) ts = src->pts;
    const AVRational tb{tb_num_, tb_den_};
    if (ts != AV_NOPTS_VALUE && tb.den > 0) {
        // 流时间戳 → 素材内部微秒（扣除媒体起点偏移）
        frame_pts_us_ = av_rescale_q(ts, tb, AVRational{1, AV_TIME_BASE}) -
                        av_rescale_q(start_pts_, tb, AVRational{1, AV_TIME_BASE});
        seek_pending_ = false; // 有可靠 PTS：seek 基准派不上用场
    } else {
        // 退化流无 PTS：按帧时长线性递推（保持时间轴单调）。
        // 首帧（has_frame_ 尚为 false）的递推基准：
        //   * seek 后首帧 → seek_base_us_（seekTo 记录的目标时刻）——
        //     若强设 0，播放中段 seek 后前向递推从 0 追目标，解码量
        //     失控且画面错帧（修复点）；
        //   * prepare 后首帧 → 0（缓存命中区间为 [0, span)）。
        frame_pts_us_ = has_frame_ ? frame_pts_us_ + frame_span_us_
                                   : (seek_pending_ ? seek_base_us_ : 0);
        seek_pending_ = false; // 基准已消费
    }
    has_frame_ = true;

    // ---- 发布帧快照（解码→渲染跨线程交付；见 PublishedFrame 注释）----
    // 像素所有权 move 进新快照（零拷贝发布）；rgba_ 变空，下一帧
    // convertToRgba 按需重新分配（等效每帧一次大块分配，成本可接受）。
    // 渲染线程正在绘制的旧发布帧由 shared_ptr 引用计数保活，不悬垂。
    auto pf = std::make_shared<PublishedFrame>();
    pf->rgba   = std::move(rgba_);
    pf->width  = width_;
    pf->height = height_;
    pf->stride = static_cast<std::uint32_t>(stride_);
    pf->pts_us = frame_pts_us_;
    publishSnapshot(std::move(pf));
    return true;
}

// ---------------------------------------------------------------------------
// frameView / frameViewAt —— 发布帧视图（渲染线程任意时刻可调；并发安全）
//
// frameView：最新发布帧（published_ 镜像槽，旧行为）。
// frameViewAt(target)：帧号寻址选帧（2026-11-30 帧同步核心）——扫环形
// 3 槽选 "pts ≤ target 的最大 pts" 帧。两读法均 acquire 配对写端
// release store；FrameView 借用快照像素，keep 持引用绘制期间不悬垂。
// ---------------------------------------------------------------------------

/// 填充 FrameView（从不可变快照借用像素；frameView/frameViewAt 共用尾段）
static bool fillFrameView(FrameView& out,
                          const std::shared_ptr<const PublishedFrame>& pf) {
    out.width  = pf->width;
    out.height = pf->height;
    out.stride = pf->stride;
    out.domain = pf->domain;
    out.pts_us = pf->pts_us; // 帧时刻导出（渲染端未来帧拒绝判据，2026-11-17）
    out.keep   = pf; // 保活：draw 期间快照引用计数 ≥ 1
    if (pf->domain == FrameDomain::CpuRgba) {
        if (pf->rgba.empty()) return false;
        out.rgba   = pf->rgba.data();
        out.native = nullptr;
    } else if (pf->domain == FrameDomain::CpuDxt) {
        // HAP DXT 直传域：裸 DXT 块流（渲染端 glCompressedTexSubImage2D 消费）
        if (pf->dxt.empty()) return false;
        out.dxt        = pf->dxt.data();
        out.dxt_format = pf->dxt_format;
        out.rgba       = nullptr;
        out.native     = nullptr;
    } else {
        // GPU 原生帧域：rgba 为空，native 持有 AVFrame 引用（GL interop 消费）
        out.rgba   = nullptr;
        out.native = pf->native;
    }
    return true;
}

bool FfmpegMediaSource::frameView(FrameView& out) const {
    const std::shared_ptr<const PublishedFrame> pf =
        published_.load(std::memory_order_acquire);
    if (!pf) return false;
    return fillFrameView(out, pf);
}

// 帧号寻址选帧（2026-11-30）：扫环形全部槽（ring_size_，默认 6），选
// pts ≤ target 的最大 pts 帧。
//  * 全部未来帧（跳转残留，旧帧 pts > 新目标）→ false：渲染端占位跳过，
//    等 seek 发布新帧——与既有"未来帧拒绝"同口径，不画错时刻内容；
//  * EOF 播尾停留：尾帧 pts ≤ target 恒成立，选尾帧（语义不变）；
//  * 单图素材 pts=0 ≤ target 恒命中唯一帧（语义不变）；
//  * pts 相等的重发布帧（HAP 补发布同帧）任取其一（内容相同）。
// 【半帧边界容差 2026-12-01】30fps@60Hz 拍节奏颤动根因修复：素材帧周期
//  （33333.33us）不是渲染拍周期（16666.67us）的整数倍，两个取整域的边界
//  差 ≤1us 在拍-帧交界处相位漂移——"该切帧的拍差 1us 切不了（帧多显 1 拍
//  =3 拍），下拍连跳（1 拍）"→ 3-1-2 交替节拍 = 用户感知的 30fps 顿挫
//  （60fps 素材帧周期与拍周期同余，恒 1 拍/帧，天然流畅——与用户实测
//  "60 流畅 30 抖"完全吻合）。修复：边界放宽半帧（target + frame_span/2）
//  ——帧边界距拍边界恒有 ≥半拍余量，节拍收敛恒定（30fps@60Hz 恒 2 拍），
//  代价 = 内容时刻提前 ≤半帧（30fps 16.7ms / 60fps 8.3ms，不可感知，
//  标准播放器 round-to-nearest 帧语义）。
// 回退开关：MS_FRAME_ADDR=0 → 直接读最新指针（旧行为，部署端一键回退；
// 开关语义见文件头 frameAddressingEnabled 注释）。
bool FfmpegMediaSource::frameViewAt(std::int64_t target_us,
                                    FrameView& out) const {
    if (!frameAddressingEnabled()) return frameView(out); // 旧行为一键回退

    // 半帧容差：单图（frame_span 未测出/0）退化为严格 ≤（唯一帧无边界）
    const std::int64_t tol = frame_span_us_ > 0 ? frame_span_us_ / 2 : 0;
    std::shared_ptr<const PublishedFrame> best;
    for (int i = 0; i < ring_size_; ++i) {
        std::shared_ptr<const PublishedFrame> pf =
            ring_[i].load(std::memory_order_acquire);
        if (!pf) continue;
        if (pf->pts_us > target_us + tol) continue; // 未来帧：拒绝（跳回过渡期）
        if (!best || pf->pts_us >= best->pts_us) best = std::move(pf);
    }
    if (!best) return false;
    return fillFrameView(out, best);
}

// ---------------------------------------------------------------------------
// publishSnapshot / clearPublished —— 发布槽统一写入口（环形 + 最新镜像）
// ---------------------------------------------------------------------------
// 【覆盖策略 2026-12-02 满速前瞻配套】空槽优先；无空槽覆盖 pts 最小（最旧）
// 槽。环形因此成为按 pts 排序的滑动窗口 [最旧…最新]：
//  * 稳态前向播放：覆盖帧（pts ≤ target 的最大 pts 帧）在窗口中部，前面
//    有 ~2 槽过期帧垫底，新帧永远挤不掉覆盖帧——水位线（领先 ≤ ring_size_
//    −2 帧）+ 本策略共同保证 ringCountAtOrBefore(target) ≥ 1 恒成立；
//  * 旧行为（发布序轮转）在深库存下会把覆盖帧挤出窗口 → 渲染选帧落空
//    → 伪回退——满速前瞻必须配套本策略；
//  * seek 残留由 seekTo 入口清池解决（跳转后环形只含新位置帧）。
// 槽扫描每帧一次（≤16 槽，<100ns），取代旧 ring_write_ 轮转指针。
void FfmpegMediaSource::publishSnapshot(
    std::shared_ptr<const PublishedFrame> pf) {
    // 空槽优先（首次填充/seek 清池后的重建路径）
    int victim = -1;
    int oldest = -1;
    std::int64_t oldest_pts = 0;
    for (int i = 0; i < ring_size_; ++i) {
        const auto s = ring_[i].load(std::memory_order_acquire);
        if (!s) { victim = i; break; }           // 空槽：直接占用
        if (oldest < 0 || s->pts_us < oldest_pts) {
            oldest = i;
            oldest_pts = s->pts_us;
        }
    }
    if (victim < 0) victim = oldest;             // 无空槽：覆盖最旧 pts
    ring_[victim].store(pf, std::memory_order_release);   // 拷贝进槽
    published_.store(std::move(pf), std::memory_order_release); // 镜像=最新
}

void FfmpegMediaSource::clearPublished() {
    for (int i = 0; i < kPublishRingSlotsMax; ++i)
        ring_[i].store(nullptr, std::memory_order_release);
    published_.store(nullptr, std::memory_order_release);
}

// 环形里 pts ≤ target 的帧数（写端线程调用；并发安全同上——
// 每槽独立原子读，逐帧快照不可变）。-1 语义不适用：空槽跳过。
// produce 短路判据 = 此计数 > 0（选帧库存覆盖目标）。
int FfmpegMediaSource::ringCountAtOrBefore(std::int64_t target_us) const {
    int n = 0;
    for (int i = 0; i < ring_size_; ++i) {
        const auto pf = ring_[i].load(std::memory_order_acquire);
        if (pf && pf->pts_us <= target_us) ++n;
    }
    return n;
}

// 环形里 pts > target 的帧数（解码领先渲染目标的帧数）——满速前瞻
// 水位线判据。与 ringCountAtOrBefore 同一并发语义。
int FfmpegMediaSource::ringCountAfter(std::int64_t target_us) const {
    int n = 0;
    for (int i = 0; i < ring_size_; ++i) {
        const auto pf = ring_[i].load(std::memory_order_acquire);
        if (pf && pf->pts_us > target_us) ++n;
    }
    return n;
}

// ---------------------------------------------------------------------------
// release —— 释放全部底层资源（可随后重新 prepare 复用实例）
// ---------------------------------------------------------------------------
void FfmpegMediaSource::release() {
    static const bool s_dbg = std::getenv("MS_CANVAS_DBG") != nullptr;
    if (s_dbg)
        std::fprintf(stderr, "media: release this=%p tid=%zu\n",
                     (const void*)this, probeTid());
    stopHapWorkers(); // HAP 并行池先行停机（join 后缓冲随下复位）
    // av_*_free 家族安全置空入参指针；close_input 同时关文件句柄
    if (pkt_)   av_packet_free(&pkt_);
    if (frame_) av_frame_free(&frame_);
    if (sw_frame_) av_frame_free(&sw_frame_); // 硬解帧下载缓冲（复用块）
    if (codec_) avcodec_free_context(&codec_); // hw_device_ctx 引用随之 unref
    if (hw_device_) av_buffer_unref(&hw_device_); // 设备引用兜底释放
    hw_pix_fmt_ = 0;
    hw_active_  = false;
    hw_type_    = HwAccelType::Soft;
    // HAP DXT 直传状态复位（工作缓冲随上下文一起作废）
    hap_active_    = false;
    dxt_format_    = 0;
    dxt_stride_    = 0;
    dxt_max_bytes_ = 0;
    dxt_.clear();
    dxt_.shrink_to_fit();
    if (fmt_)   avformat_close_input(&fmt_);
    if (sws_)   { sws_freeContext(sws_); sws_ = nullptr; }
    sws_src_fmt_ = -1;

    rgba_.clear();
    rgba_.shrink_to_fit();
    stride_      = 0;
    stream_index_ = -1;
    width_ = height_ = 0;
    tb_num_ = tb_den_ = 0;
    start_pts_ = 0;
    duration_us_    = 0;
    frame_span_us_  = 33'333;
    fps_            = 0.0;
    frame_pts_us_   = 0;
    has_frame_ = false;
    flushed_   = false;
    at_eof_    = false;     // EOF 状态随上下文一起作废
    seek_base_us_  = 0;
    seek_pending_  = false;
    // 发布槽一并清空（环形槽 ring_size_（默认 6）+ 最新镜像）：渲染线程
    // 随后的 frameView/frameViewAt 返回 false（无帧可画）。正持旧快照的
    // 渲染线程不受影响（shared_ptr 保活到绘制结束）。
    clearPublished();
    // decoded_count_ 不清零：跨 prepare 累计，供诊断统计
}

// ---------------------------------------------------------------------------
// probeDurationUs —— 容器级时长探测（静态，无解码上下文）
// 纯音频文件无视频流，prepare 的 av_find_best_stream(VIDEO) 必失败；
// 此处只 avformat_open_input + find_stream_info 读容器头（不选流、不建
// 解码器），时长取容器级 fmt->duration（AV_TIME_BASE 微秒，直通 us 域）。
// 任何失败静默返回 0（调用方以"探测失败不阻断导入"策略兜底）。
// ---------------------------------------------------------------------------
std::int64_t FfmpegMediaSource::probeDurationUs(const std::string& utf8_path) {
    AVFormatContext* fmt = nullptr;
    // 路径为 UTF-8 字节流（与 prepare 同约定）；ffmpeg 内部按 UTF-8 处理
    int ret = avformat_open_input(&fmt, utf8_path.c_str(), nullptr, nullptr);
    if (ret < 0) {
        char err[128];
        av_strerror(ret, err, sizeof(err));
        std::fprintf(stderr, "media: duration-probe open failed (%s): %s\n",
                     err, utf8_path.c_str());
        return 0;
    }
    std::int64_t dur = 0;
    ret = avformat_find_stream_info(fmt, nullptr);
    if (ret >= 0 && fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0)
        dur = fmt->duration;
    else
        std::fprintf(stderr,
                     "media: duration probe failed (ret=%d duration=%lld): %s\n",
                     ret, (long long)fmt->duration, utf8_path.c_str());
    avformat_close_input(&fmt);
    return dur;
}

} // namespace ms
