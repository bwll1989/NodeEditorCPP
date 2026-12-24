// ============================================================================
//  ConditionClipSection —— Condition 条件跳转片段专属编辑区
//
//  定位（2026-12-24 立项；同日多规则化，再按用户定案改 **switch…case…
//  default** 结构：单状态地址 + 多条件行，自上而下首条成立者生效，
//  全不成立走 default（未命中）分支；条件支持文本）。
//  编辑域 = 片段域 ms::Clip.clip_data（JSON）：
//    {"address":"/x/y",
//     "rules":[{"op":"==","value":"5","targetUs":us,"targetName":"…"}, …],
//     "defaultUs":us,"defaultName":"…"}
//  —— 单地址 = switch 判别子（StatusContainer 现值）；每条 case =
//     运算符+比较值→各自目标；targetUs/defaultUs < 0 = 不跳转（继续播放）；
//     value 统一存文本（数值/文本条件同域；文本比较忽略大小写）。
//  兼容：旧单条件扁平域（statusAddress/op/value/metUs/missUs/missName）
//  与中间态多规则域（rules[i].address）读入即迁移（取首个地址为共享
//  观察地址；miss→default）。读端迁移，写回即新域。
//  写回 = 800ms 轮询 diff（Jump 同源策略）+ 三态解析范式。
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

/// Condition 条件跳转片段专属编辑区：单地址 + 多条件行 + default 即时编辑。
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
    /// 单条 case（clip_data.rules[i] 同构；value 统一存文本）
    struct RuleData {
        QString op = QStringLiteral("==");   ///< 运算符（协议字面）
        QString value;                       ///< 比较值（文本；数值亦存文本）
        qint64  target_us = -1;              ///< 跳转目标 μs（<0 = 不跳转直行）
        QString target_name;                 ///< marker 活引用名
    };
    /// 单条条件行的控件组（与 rules_ 等长同序；结构性增删 = 全量重建）
    struct RuleWidgets {
        QWidget*     row   = nullptr;        ///< condRule<n>：单条件行容器
        QComboBox*   op    = nullptr; ///< condRule<n>Op：比较运算符
        QLineEdit*   value = nullptr; ///< condRule<n>Value：比较目标值（文本）
        QComboBox*   target= nullptr; ///< condRule<n>Target：成立目标下拉
        QLabel*      time  = nullptr; ///< condRule<n>Time：目标时刻（只读）
        QToolButton* del   = nullptr; ///< condRule<n>Del：删除本条件
    };

    void rebuildRuleWidgets();               ///< rules_ → 条件行全量重建
    void fillOpCombo(QComboBox* combo) const;        ///< 运算符下拉灌值（翻译）
    void fillMarkerCombo(QComboBox* combo,           ///< 目标下拉灌值（活引用）
                         const QString& current_name, qint64& us_inout) const;
    void refreshAddressCombo();              ///< 状态地址下拉重灌 + 当前值显示
    void refreshMarkerCombos();              ///< 全部目标下拉重灌（活引用跟随）
    void syncRuleTimeText(int idx);          ///< 第 idx 条目标时刻显示同步
    void syncDefaultTimeText();              ///< default 目标时刻显示同步
    void syncValueEnabled(int idx);          ///< exists 时置灰该行比较值
    QString serialize() const;
    void applyJson(const QString& q);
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
