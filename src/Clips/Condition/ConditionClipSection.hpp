// ============================================================================
//  ConditionClipSection —— Condition 条件跳转片段专属编辑区
//
//  定位（2026-12-24 立项；同日多规则化→去卡片化→同日再按用户定案把
//  「运算符+比较值」合并为单个 **JS 表达式**控件，语法对齐 Condition
//  节点：$input = 状态地址现值，如 "$input > 5"、"$input == 'go'"）。
//  结构 = 单状态地址（switch 判别子）+ 多表达式条件行 + default 兜底。
//  编辑域 = 片段域 ms::Clip.clip_data（JSON，v4）：
//    {"address":"/x/y",
//     "rules":[{"expr":"$input > 5","targetUs":us,"targetName":"…"}, …],
//     "defaultUs":us,"defaultName":"…"}
//  —— 每条 case = JS 表达式→各自目标（表达式为真即命中）；
//     targetUs/defaultUs < 0 = 不跳转（继续播放）。
//  兼容（读端迁移，写回即新域）：旧单条件扁平域（statusAddress/op/value/
//  metUs/missUs/missName）、中间态多规则域（rules[i].address——首个非空
//  地址提升为共享）、v3 运算符域（op+value——组装为等义 JS 表达式）。
//  写回 = 800ms 轮询 diff（Jump 同源策略）+ 三态解析范式。
//  【外部变更调和 2026-12-24】面板可见期间工作副本可能被外部换血（撤销/
//  重载/另一面板写回）——轮询每拍先 reconcileFromClip 采纳外部新值，严禁
//  旧面板状态静默覆盖（条数在内容空的丢数据根因防御）；焦点在输入框中
//  时暂缓采纳（编辑不被抢焦点内容），焦点离开后下一拍自然对齐。
//  条件源 = StatusContainer（地址下拉现取 instance()->addresses()，可手输）。
// ============================================================================

#pragma once

#include <QString>
#include <QVector>

#include <QWidget>

#include "AbstractClipInterface.h"      // ClipSectionInterface（宿主广播接口）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（编辑上下文）
#include "model/SceneModel.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QToolButton;
class QVBoxLayout;

namespace ms {

/// Condition 条件跳转片段专属编辑区：单地址 + 多 JS 表达式条件行 + default。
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
    /// 单条 case（clip_data.rules[i] 同构；条件 = JS 表达式）
    struct RuleData {
        QString expr;                        ///< JS 表达式（$input=地址现值）
        qint64  target_us = -1;              ///< 跳转目标 μs（<0 = 不跳转直行）
        QString target_name;                 ///< marker 活引用名
    };
    /// 单条条件行的控件组（与 rules_ 等长同序；结构性增删 = 全量重建）
    struct RuleWidgets {
        QWidget*    row    = nullptr;        ///< condRule<n>：单条件卡片（QGroupBox，标题"条件 n"）
        QLineEdit*  expr   = nullptr; ///< condRule<n>Expr：JS 条件表达式
        QComboBox*  target = nullptr; ///< condRule<n>Target：成立目标下拉
        QLabel*     time   = nullptr; ///< condRule<n>Time：目标时刻（只读）
        QToolButton* del   = nullptr; ///< condRule<n>Del：删除本条件
    };

    void rebuildRuleWidgets();               ///< rules_ → 条件行全量重建
    void fillMarkerCombo(QComboBox* combo,           ///< 目标下拉灌值（活引用）
                         const QString& current_name, qint64& us_inout) const;
    void refreshAddressCombo();              ///< 状态地址下拉重灌 + 当前值显示
    void refreshMarkerCombos();              ///< 全部目标下拉重灌（活引用跟随）
    void syncRuleTimeText(int idx);          ///< 第 idx 条目标时刻显示同步
    void syncDefaultTimeText();              ///< default 目标时刻显示同步
    QString serialize() const;
    void applyJson(const QString& q);
    void reconcileFromClip(); ///< 外部变更调和：clip_data 被外部换血时先采纳再写回
    void onEdited();
    Clip* boundClip();
    const Clip* boundClip() const;

    // ---- 状态 -----------------------------------------------------------------
    ClipSectionContext ctx_;   ///< 编辑上下文（clip/clip_lookup/on_edited）
    QString   address_;        ///< 共享观察地址（switch 判别子；空=条件全不成立）
    QVector<RuleData>  rules_; ///< 条件表（自上而下首条成立者生效；case 列表）
    qint64  default_us_  = -1; ///< default 目标 μs（<0 = 不跳转直行）
    QString default_name_;     ///< default marker 活引用名
    QString last_json_;        ///< 上次写回/灌值内容快照（diff 防回环）
    bool    rebuilding_ = false; ///< 重建条件行期间屏蔽编辑写回
    QTimer* poll_ = nullptr;   ///< 800ms 轮询定时器（仅可见时启动）

    // ---- 控件（objectName = 测试定位锚）--------------------------------------
    QVBoxLayout* rules_lay_     = nullptr; ///< 条件行容器布局
    QVector<RuleWidgets> rule_widgets_;    ///< 与 rules_ 等长同序的控件组
    QComboBox*   addr_combo_    = nullptr; ///< condAddress：状态地址（可编辑）
    QLabel*      live_value_    = nullptr; ///< condLive：当前值（只读）
    QComboBox*   default_combo_ = nullptr; ///< condDefault：default 目标下拉
    QLabel*      default_time_  = nullptr; ///< condDefaultTime：default 时刻（只读）
    QPushButton* add_btn_       = nullptr; ///< condAddRule：添加条件按钮
    QLabel*      hint_          = nullptr; ///< 语义说明
};

} // namespace ms
