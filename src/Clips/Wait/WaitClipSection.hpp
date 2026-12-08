// ============================================================================
//  WaitClipSection —— Wait 片段专属编辑区（等待说明）
//
//  定位（2026-12-07 Gate 拆分定案）：随 Wait 片段插件走——宿主经
//  ClipPlugInterface::createPropertySection 工厂加载。
//
//  编辑域 = 片段域 ms::Clip.clip_data（JSON）：
//    {"timeoutUs":0}  【2026-12-08 用户定案】"最长保持"属性已删除——
//    恒写 0 = 不限（等待只靠空格/播放键放行）；执行链 gate_timeout
//    兼容保留（timeoutUs>0 才启动），旧存档打开面板后即被归零。
//  写回 = 800ms 轮询 diff（Trigger 同源策略）+ 三态解析范式。
// ============================================================================

#pragma once

#include <string>

#include <QWidget>

#include "AbstractClipInterface.h"      // ClipSectionInterface（宿主广播接口）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（编辑上下文）
#include "model/SceneModel.hpp"

class QLabel;
class QTimer;

namespace ms {

/// Wait 片段专属编辑区：等待语义说明（原超时表单，2026-12-08 属性删除；
/// 800ms 轮询 diff 写回内化 + on_edited 落定）。
class WaitClipSection : public QWidget, public ClipSectionInterface {
    Q_OBJECT
    Q_INTERFACES(ClipSectionInterface)
public:
    explicit WaitClipSection(const ClipSectionContext& ctx,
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
    /// 【悬垂修复范式】工作副本片段现查（clip_lookup 优先，工厂指针兜底）
    Clip* boundClip();
    const Clip* boundClip() const;

    // ---- 控件（objectName = 测试定位锚）--------------------------------------
    QLabel* hint_ = nullptr; ///< 语义说明

    // ---- 状态 -----------------------------------------------------------------
    ClipSectionContext ctx_;   ///< 编辑上下文（clip/clip_lookup/on_edited）
    QString   last_json_;      ///< 上次写回/灌值内容快照（diff 防回环）
    QTimer*   poll_ = nullptr; ///< 800ms 轮询定时器（仅可见时启动）
};

} // namespace ms
