// ============================================================================
//  TestPatternClipSection —— 测试图片段专属编辑区（片段属性面板类型扩展区）
//
//  定位（2026-12-22 调试片段；结构对齐 LiveClipSection 先例）：
//    * 编辑域 = 绑定素材的 Asset.pattern_*（图案名/速度）——素材按
//      ctx.clip_lookup 现查（换绑安全）；写回后经 ctx.on_edited 落定
//     （宿主 sceneEdited 自动下发 + 调度器指纹失效重建 → 画面即切图案）；
//    * 图案下拉数据源 = kPatterns 表（与 PatternMediaSource::parsePatternName
//      同名值——两端同源渲染铁律：插件只发协议串，渲染归 PatternMediaSource）；
//    * 静态图案（彩条/灰阶/网格/棋盘）速度控件置灰（无动画语义）。
//  测试定位锚：objectName 前缀 pattern*（patternName/patternSpeed）。
// ============================================================================

#pragma once

#include <QWidget>

#include "AbstractClipInterface.h"      // ClipSectionInterface（宿主广播接口）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（编辑上下文）
#include "model/SceneModel.hpp"

class QComboBox;
class QDoubleSpinBox;

namespace ms {

/// 测试图片段专属编辑区：素材 pattern_* 域即时编辑（写回内化 + on_edited
/// 落定）。生命周期：作为 ClipPropertyPanel::appendSection 的子控件由
/// Qt 父子关系管理（随面板销毁）；ctx 内指针由宿主保证覆盖本控件存活期。
class TestPatternClipSection : public QWidget, public ClipSectionInterface {
    Q_OBJECT
    Q_INTERFACES(ClipSectionInterface)
public:
    /// \param ctx    编辑上下文（工作副本片段/场景/编辑落定回调）
    /// \param parent Qt 父控件（= 承载面板 ClipPropertyPanel）
    explicit TestPatternClipSection(const ClipSectionContext& ctx,
                                    QWidget* parent = nullptr);

    /// 【ClipSectionInterface】宿主广播灌值（模型→面板向）：按当前绑定
    /// 现查素材（换绑安全）→ refreshFrom。QSignalBlocker 防回环。
    void refreshFromClip(const ms::Clip* clip) override;

private slots:
    /// 任一控件变更 → 直写素材 pattern_* 全字段 + ctx.on_edited 落定回调
    void onEdited();

private:
    /// 控件当前值 → 素材 pattern_* 全字段（无条件覆盖：pattern 域只有
    /// 本区块一个写者）
    void applyTo(Asset& a) const;

    /// 【双向同步·模型→面板向】素材当前值 → 控件（refreshFromClip 落点；
    /// QSignalBlocker 防回环）
    void refreshFrom(const Asset& a);

    /// 工作副本绑定素材定位（const/非 const 双形态；按 asset_id 现查，
    /// 未绑定/类型不符返回 nullptr——写回与灌值统一防御）
    const Asset* boundAsset() const;
    Asset* writableAsset();

    /// 工作副本片段现查（clip_lookup 悬垂安全；无 lookup 时 ctx.clip 兜底）
    Clip* boundClip();
    const Clip* boundClip() const;

    // ---- 控件（objectName = 测试定位锚）---------------------------------------
    QComboBox* pattern_ = nullptr; ///< patternName：图案选择（data 存协议串）
    QDoubleSpinBox* speed_ = nullptr; ///< patternSpeed：动态图案速度倍率
                                     ///< （静态图案置灰）

    ClipSectionContext ctx_; ///< 编辑上下文（clip/scene/on_edited——值拷贝）
};

} // namespace ms
