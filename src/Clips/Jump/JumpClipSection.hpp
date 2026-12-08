// ============================================================================
//  JumpClipSection —— Jump 片段专属编辑区（跳转目标表单）
//
//  定位（2026-12-07 Gate 拆分定案）：随 Jump 片段插件走。
//  编辑域 = 片段域 ms::Clip.clip_data（JSON）：
//    {"targetUs":N,"targetName":"…"}
//  写回 = 800ms 轮询 diff（Trigger 同源策略）+ 三态解析范式。
// ============================================================================

#pragma once

#include <string>

#include <QWidget>

#include "AbstractClipInterface.h"      // ClipSectionInterface（宿主广播接口）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（编辑上下文）
#include "model/SceneModel.hpp"

class QDoubleSpinBox;
class QComboBox;
class QLabel;
class QTimer;

namespace ms {

/// Jump 片段专属编辑区：clip_data 跳转目标即时编辑。
class JumpClipSection : public QWidget, public ClipSectionInterface {
    Q_OBJECT
    Q_INTERFACES(ClipSectionInterface)
public:
    explicit JumpClipSection(const ClipSectionContext& ctx,
                             QWidget* parent = nullptr);

    /// 【ClipSectionInterface】宿主广播灌值（模型→面板向）
    void refreshFromClip(const ms::Clip* clip) override;

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    QString serialize() const;
    void applyJson(const QString& q);
    void onEdited();
    void refreshMarkerCombo(); ///< 标记点下拉重灌（ctx.marker_lookup 现取）
    Clip* boundClip();
    const Clip* boundClip() const;

    // ---- 控件（objectName = 测试定位锚）--------------------------------------
    QComboBox*      marker_combo_ = nullptr; ///< jumpMarker：标记点选择（填充目标）
    QDoubleSpinBox* target_us_   = nullptr; ///< jumpTarget：目标时刻（秒，只读显示）
    /// 引用标记名（内部状态；【2026-12-08 用户定案】无 UI——名字是活引用
    /// 键：面板显示与跳转执行均按名现查 marker 现值（marker 拖拽移位后
    /// 跟随）；targetUs 快照降级为回退值，写盘仅作引用失效兜底）
    QString target_name_;
    QLabel* hint_        = nullptr; ///< 语义说明

    // ---- 状态 -----------------------------------------------------------------
    ClipSectionContext ctx_;   ///< 编辑上下文（clip/clip_lookup/on_edited）
    QString   last_json_;      ///< 上次写回/灌值内容快照（diff 防回环）
    QTimer*   poll_ = nullptr; ///< 800ms 轮询定时器（仅可见时启动）
};

} // namespace ms
