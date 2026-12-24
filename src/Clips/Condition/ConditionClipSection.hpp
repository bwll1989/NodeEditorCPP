// ============================================================================
//  ConditionClipSection —— Condition 条件跳转片段专属编辑区
//
//  定位（2026-12-24 立项）：随 Condition 片段插件走（Jump 同构 + 条件）。
//  编辑域 = 片段域 ms::Clip.clip_data（JSON）：
//    {"statusAddress":"/x/y","op":"==","value":N,
//     "metUs":us,"metName":"…","missUs":us,"missName":"…"}
//  —— metUs/missUs < 0 = 该分支不跳转（继续播放）。
//  写回 = 800ms 轮询 diff（Jump 同源策略）+ 三态解析范式。
//  条件源 = StatusContainer（地址下拉现取 instance()->addresses()，可手输）。
// ============================================================================

#pragma once

#include <string>

#include <QWidget>

#include "AbstractClipInterface.h"      // ClipSectionInterface（宿主广播接口）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（编辑上下文）
#include "model/SceneModel.hpp"

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QTimer;

namespace ms {

/// Condition 条件跳转片段专属编辑区：条件 + 双分支目标即时编辑。
class ConditionClipSection : public QWidget, public ClipSectionInterface {
    Q_OBJECT
    Q_INTERFACES(ClipSectionInterface)
public:
    explicit ConditionClipSection(const ClipSectionContext& ctx,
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
    void refreshAddressCombo();              ///< 观察地址下拉重灌（现有地址）
    void refreshMarkerCombos();              ///< 双分支目标下拉重灌（活引用）
    void syncBranchTimeText();               ///< 双分支只读时刻显示同步
    void syncValueEnabled();                 ///< exists 时置灰数值框
    Clip* boundClip();
    const Clip* boundClip() const;

    // ---- 控件（objectName = 测试定位锚）--------------------------------------
    QComboBox*      addr_combo_ = nullptr; ///< condAddress：观察地址（可编辑）
    QComboBox*      op_combo_   = nullptr; ///< condOp：比较运算符
    QDoubleSpinBox* value_spin_ = nullptr; ///< condValue：比较目标值
    QComboBox*      met_combo_  = nullptr; ///< condMet：达成目标下拉
    QComboBox*      miss_combo_ = nullptr; ///< condMiss：未达成目标下拉
    QLabel*         met_time_   = nullptr; ///< condMetTime：达成目标时刻（只读）
    QLabel*         miss_time_  = nullptr; ///< condMissTime：未达成目标时刻（只读）
    QLabel*         live_value_ = nullptr; ///< condLive：观察地址当前值（只读）
    QLabel*         hint_       = nullptr; ///< 语义说明
    /// 引用标记名（内部状态；活引用键——面板显示与跳转执行均按名现查
    /// marker 现值；Us 快照降级为回退值，写盘仅作引用失效兜底）
    QString met_name_;
    QString miss_name_;

    // ---- 状态 -----------------------------------------------------------------
    ClipSectionContext ctx_;   ///< 编辑上下文（clip/clip_lookup/on_edited）
    qint64    met_us_   = -1;  ///< 达成分支目标 μs（<0 = 不跳转直行）
    qint64    miss_us_  = -1;  ///< 未达成分支目标 μs（<0 = 不跳转直行）
    QString   last_json_;      ///< 上次写回/灌值内容快照（diff 防回环）
    QTimer*   poll_ = nullptr; ///< 800ms 轮询定时器（仅可见时启动）
};

} // namespace ms
