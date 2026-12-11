// ============================================================================
//  PreviewRenderer.hpp —— Editor 预览所见即所得渲染器（第七迭代：解码线程化）
//
//  职责：把 display 端的渲染管线（解码→调度→映射→合成）以【异步拉模式】
//  接入 Editor 预览画布——GUI 线程零解码零合成：
//    * buildPreviewDrawList（整画布视作一块虚拟屏，多屏布局拼合显示；
//      可见性/有效尺寸/z 序与正式渲染同源，两端同帧同结论）——在 GUI 线程
//      执行（纯几何解算，微秒级，读 Scene 无跨线程竞争）；
//    * MediaScheduler 逐项 produce（本地独立解码实例，与 display 端隔离）
//      + SoftRenderer 软件合成——在工作线程执行（重活全部离场）；
//    * paintEvent 只取"最新合成完成的帧"上屏（互斥快照，零阻塞）。
//
//  播放头状态机（本地独立时钟，不依赖 display 在线；语义对齐
//  EditorRuntime::cmdPlay：Idle → 从头播，Paused → 从暂停点续播）：
//    play()   Idle→从头 / Paused→从暂停点续播（幂等：Playing 时不重置）
//    pause()  冻结当前播放头
//    stop()   归零回 Idle
//    seekTo() 任意态跳转（播放态重置推进锚点，不中断播放）
//  【显示端解耦（2026-11-03）】Editor 集成采用"外部喂时"模式：不调
//  play/tick/pause，播放头由 EditorWindow::echoSessionClock 统一喂
//  seekTo(会话时钟)——预览与时间轴游标同源同值（单一时间权威），
//  无显示端也照常预览。play/tick/pause 保留给独立使用与状态机测试
//  （PreviewRendererTest 验证语义）。
//
//  线程模型（对齐 display 端 RenderThread 架构，2026-11-03 卡死终修）：
//    * GUI 线程：状态机 + 请求提交 + 结果取用。render() 检测输入变化
//      （内容版本 rev / 播放头 / 合成尺寸）→ 构建绘制列表快照（DrawItem
//      标量 + Asset 值拷贝，不借用 Scene 内部指针）→ 投递最新请求（单槽
//      覆盖，天然合并风暴）→ 返回最近交付帧（可能滞后一拍）。
//    * 工作线程：等待请求 → 快照拷贝 → 逐项解码+合成 → 深拷贝结果帧 →
//      经 frame_ready 回调（跨线程！）通知 GUI 排队重绘。worker 永远只
//      渲染最新请求：拖动播放头时旧请求作废，不堆积延迟。
//    * MediaScheduler/SoftRenderer 单线程契约由"只在 worker 使用"满足；
//      clearMediaCache 的 scheduler_.clear() 经标志位转发到 worker 执行。
//    * Scene 读取仅在 GUI 线程（buildPreviewDrawList）；worker 只接触
//      快照，与工作副本的并发编辑（拖拽/属性修改）完全解耦。
//
//  降级语义：素材类型未注册（Text/Audio）或解码失败 → 该片段区域保持
//  画布底色（与 display 端"素材缺失渲染黑帧"行为一致）；无场景/画布
//  非法时 render 返回 false，画布回退棋盘格占位画法。
// ============================================================================

#pragma once

#include <chrono>
#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <QImage>
#include <QPointer>
#include <QRect>

class QWidget;

#include "engine/MediaFactory.hpp"
#include "engine/MediaScheduler.hpp"
#include "engine/ScreenMapper.hpp"   // buildPreviewDrawList + DrawItem
#include "engine/SoftRenderer.hpp"
#include "media/HwAccel.hpp"         // 硬解配置（第三步：cuda 硬解进预览）
#include "model/SceneModel.hpp"

class Scene; // ms::Scene 前置（ms 命名空间在 include 中展开）

namespace ms {

class PreviewRenderer {
public:
    /// 【交付模式】worker 产出的帧交付形态：
    ///   * SoftCompose —— 现状全保留：worker 端 SoftRenderer CPU 合成
    ///     完整画布帧，pull(QImage) 取整帧（测试基准路径 + 回退兜底）；
    ///   * GpuDeliver —— GL 直通（2026-11-04 预览管线 GL 化）：worker 只
    ///     逐项解码并快照各片段【源帧】（DrawItem 标量 + QImage 深拷贝），
    ///     合成挪到 GUI paintGL 内由 GlRenderer(ExternalCtx) 完成——
    ///     解码照旧离场 GUI，合成从 CPU 逐像素（4.6ms@1080p）变为 GPU
    ///     shader，且消除整帧深拷贝的 8MB 传递（逐片段源帧通常更小）。
    enum class DeliverMode : std::uint8_t {
        SoftCompose = 0, ///< CPU 合成整帧（缺省；与历史行为逐字节一致）
        GpuDeliver  = 1, ///< 逐项源帧交付，paintGL 内 GL 合成直呈
    };

    /// \param assets_root 素材根目录（与 display 端同源 IniConfig [common]；
    ///        空 = 不注册解码器，全部片段占位降级）
    /// \param clock_fn 时钟读法（对齐 ClockProvider.alignedNowUs 同域；
    ///        缺省用 steady 时钟——测试可注入虚拟时钟）
    /// \param mode 交付模式（缺省 SoftCompose=历史行为；装配点按 GL 探测
    ///        结果选择 GpuDeliver——见 EditorWindow 装配注释）
    explicit PreviewRenderer(
        std::string assets_root,
        std::function<std::int64_t()> clock_fn = {},
        DeliverMode mode = DeliverMode::SoftCompose);

    /// 析构：停工作线程（置退出标志 + join；join 前回调不会再触发，
    /// 保证持有回调引用的一方安全销毁）
    ~PreviewRenderer();

    PreviewRenderer(const PreviewRenderer&)            = delete;
    PreviewRenderer& operator=(const PreviewRenderer&) = delete;

    // ---- 场景绑定（工作副本外部拥有；指针须持续有效）----
    void setScene(const Scene* s);

    // ---- 播放状态机（2026-11-22 治本：锚点纯函数化 + 跨线程读）----------
    // playheadUs() = playing ? base + (now − t0) : base（连续斜线，非阶梯
    // 折叠）；播放状态转换（play/pause/stop/seekTo/setScene）仍只在 GUI
    // 线程写，读端开放给任意线程——PlaybackSendScheduler（发送调度线程）
    // 以 preview_->playing()/playheadUs() 为时钟源之一（会话播放优先，
    // 无显示端时退预览状态机）。playhead_mutex_ 保护三状态字段；clock_fn_
    // 构造期定死只读。锁外调时钟：clock lambda 会回调本类 playheadUs()
    //（controller 双域时钟），锁内直调自锁。
    void play();
    void pause();
    void stop();
    void seekTo(std::int64_t us);
    bool playing() const;
    std::int64_t playheadUs() const;

    /// 播放中推进播放头（QTimer ~33ms 驱动；非播放态无操作）。【2026-11-22
    /// 治本后职责收缩】只做"把斜线读数折叠进 base"（幂等校准），不再是
    /// 播放头前进的机制——播放头读数恒为纯函数（playheadUs），pump/时钟源
    /// 直接取纯值。保留给 controller tick（40ms 回显节拍）与状态机测试。
    /// \return 播放头是否发生变化（调用方据此决定是否重绘画布）
    bool tick();

    // ---- 引擎驱动接口（GUI 泵定时调用；对齐 display 端"渲染循环独立、
    // ---- 窗口只拉帧"的架构，2026-11-03 第八迭代）--------------------------
    /// 【泵】状态变化检测 + 快照提交：输入（内容版本/播放头/合成尺寸）相对
    /// 上次提交有变化时，构建绘制列表快照并投递最新请求。内置三重节流闸门：
    /// 距上次提交不足 max(33ms, 上轮渲染耗时, 1000/PreviewFpsCap) 时跳过
    /// ——解码慢自动降帧（CPU 自适应）+ 帧率上限档（General/PreviewFpsCap
    /// 质量档，解码/合成/上传随提交率线性降载）；100ms 交互硬上限保留
    ///（拖动中最多 100ms 必提交一拍，跟手不受节流影响）。
    /// 调用节奏由调用方定时器决定（预览画布泵 33↔150ms 档位自适应）。
    void pump();

    /// 【拉帧】取最新合成完成帧（不触发任何解码/提交；尚无完成帧返回
    /// false，画布回退占位画法）。worker 出帧经 frame_ready 回调触发重绘。
    /// \param out 输出 QImage（最近交付帧的共享拷贝）
    /// \param domain 可空出参：本帧覆盖的【画布域矩形】（内容包围盒——
    ///        起点可为负坐标：素材/screen 放到画布负区域也进预览域）。
    ///        画布贴图按此矩形映射（不再是固定的 (0,0,canvas_w,canvas_h)）
    /// 仅 SoftCompose 模式有效（GpuDeliver 走 pullGpu）。
    bool pull(QImage& out, QRectF* domain = nullptr);

    // ---- GpuDeliver 交付形态（GL 直通路径）---------------------------------
    /// 逐项交付单元：绘制项标量快照（affine/rotation/canvas_*/inv_map/
    /// opacity 全在——GL 合成所需信息齐备；clip/screen/asset 指针恒空）
    /// + 该片段解码出的源帧：
    ///   * CPU 域（软解/硬解下载回退）：frame 携带 RGBA8888 深拷贝；
    ///   * GPU 域（③阶段 cuda 硬解 0 拷贝，2026-11-05 第三步）：native
    ///     携带 AVFrame 保活引用（data[] = CUDA 显存指针），frame 为空
    ///     ——paintGL 内 interop D2D 直进纹理，零下载。
    ///   * DXT 域（2026-11-17 软解退役）：worker 恒不填 frame——裸块
    ///     直透 GL 压缩纹理；QPainter 回退由消费端现场解码兜底。
    struct DeliverItem {
        DrawItem item;  ///< 绘制项（合成域坐标；见 Request.w/h）
        /// clip 身份（对应请求 clip_ids[i]）：paintGL3D 贴图按 id 精确
        /// 匹配场景片段——几何最近匹配在同层邻近片段间会错配（A 的帧
        /// 画到 B 的面片上），id 匹配未命中即棋盘格占位（宁缺勿错）
        std::string clip_id;
        QImage   frame; ///< CPU 源帧（Format_RGBA8888；行距=width*4 无填充）
        /// CPU 域快照保活（2026-11-23 零拷贝）：非空 = frame 包裹源端
        /// 不可变快照的外部缓冲（Live Feed 快照/视频 PublishedFrame——
        /// 发布方 move 移交、本槽引用保活到绘制结束），worker 不再深拷贝；
        /// 空 = frame 自持像素（深拷贝语义，历史行为）。
        std::shared_ptr<const void> frame_keep;
        /// GPU 域句柄（AVFrame 引用计数保活；非空 = GpuCudaNv12 交付）
        std::shared_ptr<const void> native;
        int gpu_w = 0, gpu_h = 0; ///< GPU 帧尺寸（native/dxt 非空时有效）
        /// DXT 压缩帧（CpuDxt 域；frame/native 均空且 dxt 非空时有效）——
        /// HAP 裸块直透 2D composeGpuFrame 与 3D Canvas3DGl（压缩纹理
        /// 直传，采样时硬件解压）；keep 保活 PublishedFrame 到绘制结束。
        std::shared_ptr<const void> dxt_keep;
        const std::uint8_t* dxt = nullptr;   ///< 裸 DXT 块流（行主序 4×4 块）
        std::uint32_t dxt_format = 0;        ///< GL 内部格式（0x83F0/0x83F3）
        std::uint32_t dxt_stride = 0;        ///< 块行字节距
        /// 【内容键 2026-12-03 纹理脏检查】asset_id#checksum —— 素材内容
        /// 身份（同 id 换文件时 checksum 变化 → 键失效 → 强制重传）。
        /// 与 src_pts_us 组成 (内容身份, 帧身份) 二元组：Canvas3DGl 据此
        /// 判定"同一交付帧的重复 paint"（拖视图/缩放/标注层重绘——pullGpu
        /// 返回同一批 items 的每次 paint 都会 drawClipFace）跳过全量
        /// texSubImage。生命周期随本项（GUI 贴图在交付帧有效期内消费）。
        std::string content_key;
        /// 源帧 pts（us）：>0 = 有时间轴的视频帧（内容键有效）；≤0
        /// （Live/Text 无时间轴源——内容逐帧可变但 pts 恒 0）= -1 =
        /// 脏检查豁免，恒上传（保守正确：宁可多传不可冻结）。
        std::int64_t src_pts_us = -1;
    };
    /// 【拉帧·GL 直通】取最新逐项交付（与 pull 同一"新帧才拷出"语义）：
    /// \param out_items 本帧全部可绘片段（z 序=合成序，逐项 draw 即可）
    /// \param out_w/out_h 合成域尺寸（绘制项坐标系；beginFrame 参数）
    /// \param out_domain 本帧内容域（画布坐标，可负起点——控件贴图映射用）
    /// \return false = 尚无完成帧（画布回退占位/软路径）
    bool pullGpu(std::vector<DeliverItem>& out_items,
                 int& out_w, int& out_h, QRectF& out_domain);

    /// 交付模式（装配只读；worker 按模式走不同产出分支）
    DeliverMode deliverMode() const noexcept { return mode_; }

    /// 【阶段2 面片精确化】最近交付帧对应的播放头（pullGpu 出新帧时与
    /// items 同步更新）——逐屏 buildDrawList 的解算时刻必须与交付帧的
    /// 素材帧同源（同一 t），否则播放中几何与内容错位一拍。
    /// 尚无交付帧时 0（调用方以 pullGpu 返回值为准决定是否消费）。
    std::int64_t deliveredPlayheadUs() const noexcept {
        return delivered_playhead_;
    }

    /// 【CUDA 0 拷贝协商旗标】GpuDeliver 模式下构造时乐观置位（与解码源
    /// 共享同一 shared_ptr——interop 探测失败渲染端翻 false，解码端下一帧
    /// 自动回退下载路径）。nullptr = 硬解未启用（SoftCompose/MS_PREVIEW_HW
    /// =none）。SceneCanvasWidget 建预览 GlRenderer(ExternalCtx) 时取用
    /// ——两端同旗标是 0 拷贝协商的前提（发布端/消费端必须同为已协商态）。
    std::shared_ptr<std::atomic_bool> gpuDeliveryFlag() const noexcept {
        return hw_cfg_.gpu_delivery_ok;
    }

    /// 场景内容变化后调用：递增内容版本（拖拽片段/属性编辑后由
    /// SceneCanvasWidget::refresh 统一触发；下一次 render 提交新请求）
    void invalidate();

    /// 【泵档位联动 2026-12-03】距最近一次"内容可能变化"的 GUI 活动的
    /// 毫秒数（steady_clock）：play/stop/seekTo/invalidate/setTargetSize
    /// （真变化分支）各自 touch。SceneCanvasWidget 的 pull 泵据此待机
    /// 降频（33↔150ms 档）：活动后 500ms 内保持全速（seek/编辑/开播
    /// 即时跟上），静置且无 Live 素材才进省电档。GUI 线程写读，atomic
    /// 仅防跨拍竞态。
    std::int64_t msSinceActivity() const noexcept {
        return steadyNowMs() -
               last_activity_ms_.load(std::memory_order_relaxed);
    }

    /// 【预览质量档位 2026-12-03】回放帧率上限（fps）：泵提交节流的第三
    /// 道闸门——min_interval = max(33ms, 上轮渲染耗时, 1000/cap)。提交率
    /// 是预览全链路的节拍源（produce 缓存命中语义使解码率天然跟随提交
    /// 率，合成/纹理上传同拍），一个闸门即让解码 CPU、软/硬合成、纹理
    /// 上传随档位线性降载——"降回放质量换性能"的代理模式思路。Live 实时
    /// 流的恒提交路径同样经过本闸门（同语义）。cap<=0 = 不限（回退双
    /// 闸门历史行为）；交互跟手的 100ms 硬上限保留不受影响。装配点
    ///（MainWindow 构造期）从 ConfigManager General/PreviewFpsCap 注入；
    /// 仅影响 editor 预览画布，display 端输出不受影响。
    void setPreviewFpsCap(int fps) noexcept { preview_fps_cap_ = fps; }

    /// 合成降采样上限（画布 setTargetSize 通知预览显示区域像素数；
    /// 合成尺寸 = 画布等比缩到上限内，<=0 或上限≥画布 = 1:1 不缩）
    /// 仅在尺寸真变化时递增内容版本（paintEvent 每帧都会调用）
    void setTargetSize(int max_w, int max_h);

    /// 素材表变化后清空解码缓存（导入/删除素材后调用）：
    /// 清理动作经标志位转发到工作线程执行（scheduler 单线程契约），
    /// 并递增内容版本确保下一帧重建实例
    void clearMediaCache();

    /// 【跨线程】出帧重绘目标（2026-11-16 自宿主 setFrameReadyCallback
    /// 收编）：工作线程合成完成后经 QMetaObject::invokeMethod 排队
    /// QWidget::update（QueuedConnection）——通知 GUI 线程上屏新帧，
    /// 与画布 33ms 拉帧泵互补（泵保最终一致，本通知保低延迟）。
    /// 目标由显示其帧的控件自注册（画布 setPreviewRenderer 注入点）；
    /// QPointer 目标析构自动置空。目标生命周期须覆盖本渲染器
    ///（析构 join 后不再触发——与原回调同契约）。
    void setRepaintTarget(QWidget* w);

private:
    /// 活动时间戳（msSinceActivity 基准；GUI 线程 play/stop/seekTo/
    /// invalidate/setTargetSize 各自 touch——状态机方法尾部一行）
    static std::int64_t steadyNowMs() noexcept;
    void touchActivity() noexcept {
        last_activity_ms_.store(steadyNowMs(), std::memory_order_relaxed);
    }
    std::atomic<std::int64_t> last_activity_ms_{0};

    // ---- 工作线程消息（锁保护；GUI 写请求 / worker 写结果）----
    struct Request {
        std::vector<DrawItem> items;  ///< 绘制项快照（标量；asset 指针
                                      ///< 指向本快照 assets，不借用 Scene）
        std::vector<Asset>    assets; ///< 素材值拷贝（快照自持，指针稳定）
        /// clip id 平行数组（与 items 下标对齐）：pump 在 clip 指针置空
        /// 前从工作副本收集——worker 组装 DeliverItem 时透传，GUI 侧贴图
        /// 按 id 精确匹配（修复几何最近匹配的错配：文本帧缺失时同层
        /// 邻近视频帧被误配给文本片段，显示别人的内容）
        std::vector<std::string> clip_ids;
        int w = 0, h = 0;             ///< 合成尺寸（降采样后）
        double dom_x = 0.0, dom_y = 0.0; ///< 本帧内容域（画布坐标；预览
                                         ///< 虚拟屏矩形——可为负起点，见
                                         ///< computeContentRect）
        double dom_w = 0.0, dom_h = 0.0;
        std::uint64_t epoch = 0;      ///< 单调递增；worker 只渲染最新
        std::int64_t playhead_us = 0; ///< 请求对应的播放头（【阶段2 面片
                                      ///<  精确化】透传到 Result——GUI 侧
                                      ///<  逐屏 buildDrawList 须与交付帧
                                      ///<  同一时刻，几何/帧不脱拍）
    };
    struct Result {
        QImage frame;                 ///< 深拷贝合成帧（SoftCompose 产出）
        std::vector<DeliverItem> items; ///< 逐项交付（GpuDeliver 产出）
        int comp_w = 0, comp_h = 0;   ///< GpuDeliver 合成域尺寸（items 坐标系）
        std::uint64_t epoch = 0;      ///< 对应请求的代数
        double dom_x = 0.0, dom_y = 0.0; ///< 请求内容域透传（贴图映射用）
        double dom_w = 0.0, dom_h = 0.0;
        std::int64_t playhead_us = 0; ///< 对应请求的播放头（透传）
    };

    /// 合成尺寸解算（内容域钳制 8192 + setTargetSize 等比降采样；GUI 线程）
    void computeSize(int& w, int& h) const;
    /// 内容域解算（GUI 线程）：画布 ∪ 全部 screens ∪ 全部 clips（有效
    /// 尺寸）的轴对齐包围盒——预览虚拟屏。负坐标素材/出画布屏幕也进域
    /// （无限画布语义：预览范围由【内容】决定而非 canvas 矩形）。
    /// 结果写 content_rect_（GUI 线程 only；pump 每次提交前重算）
    void computeContentRect();
    /// 工作线程主循环：等待 → 快照 → 解码合成 → 交付 → 回调
    void workerLoop();

    MediaFactory  factory_;    ///< 本地素材源工厂（Video+Image 注册）
    MediaScheduler scheduler_; ///< 源实例缓存（按 asset_id；仅 worker 使用）
    SoftRenderer  renderer_;   ///< 软件合成（与 display 端同一实现；仅 worker）
    DeliverMode   mode_;       ///< 交付模式（构造传入；只读）
    HwAccelConfig hw_cfg_;     ///< 硬解配置（构造装配；creator 闭包捕获）
    Screen        preview_scr_; ///< 预览虚拟屏（内容包围盒；buildPreviewDrawList 用）
    // 【ortho_preview_ 已删除 2026-11-18】预览正交模式退役——合成恒与
    // display 同源（透视）。
    QRectF        content_rect_{0, 0, 0, 0}; ///< 内容域画布矩形（GUI 线程
                                             ///< computeContentRect 维护）
    QRectF delivered_domain_{0, 0, 0, 0}; ///< 最近交付帧的内容域（pull 出参）

    const Scene* scene_ = nullptr;
    std::function<std::int64_t()> clock_fn_; ///< 时钟读法（注入对齐同域）
    std::string assets_root_;

    // ---- 播放状态机（playhead_mutex_ 保护；写仅 GUI 线程状态转换，读
    // ---- 开放任意线程——发送调度线程时钟源，见 playheadUs 注释）----
    mutable std::mutex playhead_mutex_;   ///< 状态三件套锁（mutable：const 读）
    bool         playing_     = false;
    std::int64_t playhead_us_ = 0; ///< 冻结值/推进基准（Paused/Idle 语义值；
                                   ///  播放期 = 本段起点 base，读数恒为
                                   ///  base + (now − t0) 纯函数）
    std::int64_t t0_us_       = 0; ///< 本段播放的时钟起点（play/seek 时重置）

    // ---- 请求去重（仅 GUI 线程触碰，无锁）----
    int target_w_ = 0, target_h_ = 0;    ///< 合成降采样上限（显示尺寸）
    std::uint64_t rev_ = 1;              ///< 内容版本（invalidate 等递增）
    std::uint64_t posted_rev_ = 0;       ///< 已投递请求的内容版本
    std::int64_t  posted_playhead_ = -1; ///< 已投递请求的播放头
    int           posted_w_ = 0, posted_h_ = 0; ///< 已投递请求的合成尺寸
    std::uint64_t next_epoch_ = 0;       ///< 请求代数发生器
    std::uint64_t delivered_epoch_ = 0;  ///< 已交付结果的代数
    QImage        delivered_frame_;      ///< 最近交付帧（SoftCompose；GUI 读取）
    std::vector<DeliverItem> delivered_items_; ///< 最近逐项交付（GpuDeliver）
    int           delivered_w_ = 0, delivered_h_ = 0; ///< GpuDeliver 合成域
    std::int64_t  delivered_playhead_ = 0; ///< 最近交付帧的播放头（Request
                                           ///  透传；逐屏解算同时刻依据）
    std::chrono::steady_clock::time_point last_submit_tp_{}; ///< 上次提交时刻
                                                             ///< （自适应节流）
    int preview_fps_cap_ = 0; ///< 预览回放帧率上限 fps（0=不限；
                              ///  setPreviewFpsCap 注入，GUI 线程 pump 读）

    // ---- 工作线程共享（mutex_ 保护）----
    std::mutex              mutex_;
    std::condition_variable cv_;
    bool     quit_          = false; ///< 退出标志
    bool     clear_pending_ = false; ///< 待执行的 scheduler_.clear()
    Request  req_;                   ///< 最新请求（单槽覆盖 = 风暴合并）
    Result   result_;                ///< 最新完成结果
    std::int64_t last_render_cost_us_ = 0; ///< 上轮渲染耗时（worker 写，
                                           ///< pump 自适应节流读；锁内）
    QPointer<QWidget> repaint_target_; ///< 出帧重绘目标（锁内读写；worker
                                       ///< 排队 update——见 setRepaintTarget）

    std::thread worker_; ///< 工作线程（最后声明：构造完毕再启动）
};

} // namespace ms
