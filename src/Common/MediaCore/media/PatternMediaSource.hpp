// ============================================================================
//  PatternMediaSource —— 测试图媒体源（IMediaSource 实现；2026-12-22 调试片段）
//
//  定位（§4.7 扩展点："新增媒体类型 = 1 个 IMediaSource 实现 + 1 行注册"）：
//    * 程序化渲染的内置测试图/动态图案（无文件、随场景 pb 分发，同 Text/
//      Live 模式）：SMPTE 彩条 / 灰阶 / 网格准星 / 棋盘 / 滚动条纹 / 帧计数
//      圆盘 / 彩色纹理网格；
//    * 帧尺寸 = asset.width/height（编辑器建素材时定，默认 1920x1080）；
//    * 静态图案（smpte/gray/grid/checker/texture）：prepare 期渲染一次，
//      produce 任意时刻恒命中（与 Text 单帧媒体同语义）；
//    * 动态图案（scroll/framecount）：produce(media_us) 按 media_us 现算
//      相位重绘——媒体时间冻结（暂停）图案即冻结，与"测试片段跟随时间轴"
//      语义一致（固定基准速度，无速度倍率——2026-12-24 用户定案删除）。
//
//  线程契约：与 FfmpegMediaSource 一致——prepare/produce 在解码驱动线程
//  （MediaScheduler::ensureSource/produce），frameView 在渲染线程。动态图案
//  每帧发布【不可变快照】（shared_ptr<const Frame>，锁内指针交换），渲染
//  线程 frameView 取快照 + keep 保活：draw 期间解码线程继续发布新帧也不
//  悬垂（FrameView.keep 契约，与 FfmpegMediaSource 发布槽同款并发模型）。
// ============================================================================
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "engine/MediaFactory.hpp"

namespace ms {

class PatternMediaSource : public IMediaSource {
public:
    AssetKind kind() const noexcept override { return AssetKind::TestPattern; }

    /// 不可变帧缓冲快照（发布后永不再写——渲染线程经 keep 保活零悬垂）
    struct Frame {
        int w = 0;
        int h = 0;
        std::vector<std::uint8_t> rgba; ///< 行主序 RGBA，stride = w*4
    };

    /// 图案种类（与 PatternPayload.name 一一对应；未知值落回 Smpte）
    enum class PatternId {
        Smpte,      ///< SMPTE 彩条（75% 幅度标准布局）
        Gray,       ///< 灰阶条（16 级）
        Grid,       ///< 网格准星
        Checker,    ///< 棋盘格
        Scroll,     ///< 滚动条纹（动态）
        FrameCount, ///< 帧计数圆盘（动态：25fps 循环 0..24）
        Texture,    ///< 彩色纹理网格（HSV 色域块 + 十六进制标签）
    };

    /// 解析载荷并渲染初始帧（无文件 IO，失败仅限内部错误——可重试语义与
    /// 视频源一致）
    bool prepare(const Asset& asset) override;

    /// 静态图案恒命中；动态图案按 media_us 现算相位（相位推进才重绘发布）
    bool produce(std::int64_t media_us) override;

    /// 帧视图（CpuRgba 域；keep 持快照——动态图案解码线程持续发布新帧，
    /// 渲染线程 draw 期间缓冲必须保活）
    bool frameView(FrameView& out) const override;

    void release() override;

private:
    bool prepareFrame(const Asset& asset);
    void publish(std::shared_ptr<const Frame>&& f);
    bool renderFrame(PatternId id, std::int64_t phase_us,
                     std::shared_ptr<Frame>& out) const;

    // ---- 图案渲染器（无状态静态；两端同源铁律）----
    static void drawSmpte(Frame& f);
    static void drawGray(Frame& f);
    static void drawGrid(Frame& f);
    static void drawChecker(Frame& f);
    static void drawScroll(Frame& f, std::int64_t phase_us);
    static void drawFrameCount(Frame& f, std::int64_t phase_us);
    static void drawTexture(Frame& f);

    // ---- 装配状态（prepare 写一次，produce/frameView 只读）------------------
    PatternId pattern_ = PatternId::Smpte;
    bool      animated_ = false; ///< 动态图案（scroll/framecount）

    /// 已发布帧快照（produce 线程写 / 渲染线程读，锁内指针交换；
    /// 像素渲染在锁外——锁只覆盖指针赋值，渲染线程每帧一次加锁开销可忽略）
    mutable std::mutex publish_mutex_;
    std::shared_ptr<const Frame> published_;
    std::int64_t last_phase_us_ = -1; ///< 动态图案去重（同相位不重绘）
};

} // namespace ms
