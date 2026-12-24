// ============================================================================
//  ConditionClipSection 实现 —— switch…case…default 条件跳转（JS 表达式版）
//
//  交互约定（2026-12-24 多规则化→JS 表达式合并→同日定案每条条件一张
//  QGroupBox 卡片，标题"条件 n"标识序号）：
//    * 结构 = 单一状态地址（switch 判别子，StatusContainer 现值）+ N 条
//      条件行（case：JS 表达式→各自目标）+ default 兜底行；自上而下
//      首条成立者生效跳其目标；全部不成立走 default（未命中，原 miss
//      语义）；目标 <0 = 不跳转直行；
//    * 表达式 = 任意 JS（QJSEngine 求值；`$input` = 状态地址现值）——
//      Condition 节点同源语法（$input 全局属性注入）；
//    * 写回 = 800ms 轮询 diff（可见时）；三态解析范式（空串=默认/解析
//      失败=保现值+qWarning/成功才动快照）；
//    * 目标下拉首项 = 不跳转（data=-1 哨兵），次项 = 回到起点（0），
//      其后 = 宿主标记（活引用：按名现查现值；引用失效回退哨兵）；
//      哨兵/回到起点不落引用名（内建项不是 marker 引用）；
//    * 条件行增删 = 全量重建（编辑信号在灌值后才连接，天然防回环）；
//      行容器必须 rules_lay_->addWidget(...)（漏=悬浮裁剪，12-24 实证）。
// ============================================================================

#include "ConditionClipSection.hpp"

#include <QApplication>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "Common/Devices/StatusContainer/StatusContainer.h" // addresses()/last()

namespace ms {

namespace {

/// 目标"不跳转（继续播放）"哨兵值（下拉 data 与 clip_data targetUs 同源）
constexpr qlonglong kNoJumpSentinel = -1;

/// v3 运算符域（op+value）→ v4 JS 表达式等义组装（读端迁移；与执行链
/// QtTimelineModelAdapter 的同名迁移同语义——改这里必须同步那边）。
/// 数值走 JS 宽松比较（自动转数，NaN 比较恒 false = 旧"不可数值化不
/// 成立"）；文本路径 toLowerCase 双侧（旧语义文本忽略大小写）。
QString conditionExprFromOpValue(const QString& op, const QString& value) {
    // JS 单引号字符串字面量（反斜杠/引号/换行转义）
    auto jsStr = [](const QString& s) {
        QString out = s;
        out.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
        out.replace(QLatin1Char('\''), QLatin1String("\\'"));
        out.replace(QLatin1Char('\n'), QLatin1String("\\n"));
        out.replace(QLatin1Char('\r'), QLatin1String("\\r"));
        return QStringLiteral("'%1'").arg(out);
    };
    bool ok_num = false;
    const double num = value.trimmed().toDouble(&ok_num);

    if (op == QLatin1String("==") || op == QLatin1String("!=")) {
        // 旧语义数值优先：比较值可数值化走数值比较；否则文本忽略大小写
        if (ok_num)
            return QStringLiteral("$input %1 %2")
                .arg(op, QString::number(num, 'g', 15));
        const QString met = QStringLiteral(
            "String($input).toLowerCase() == %1").arg(jsStr(value.toLower()));
        return op == QLatin1String("==") ? met
                                         : QStringLiteral("!(%1)").arg(met);
    }
    if (op == QLatin1String(">") || op == QLatin1String(">=")
        || op == QLatin1String("<") || op == QLatin1String("<=")) {
        if (!ok_num) return QStringLiteral("false"); // 不可数值化=恒不成立
        return QStringLiteral("$input %1 %2")
            .arg(op, QString::number(num, 'g', 15));
    }
    if (op == QLatin1String("contains"))
        return QStringLiteral("String($input).toLowerCase().includes(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("notcontains"))
        return QStringLiteral("!String($input).toLowerCase().includes(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("startsWith"))
        return QStringLiteral("String($input).toLowerCase().startsWith(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("endsWith"))
        return QStringLiteral("String($input).toLowerCase().endsWith(%1)")
            .arg(jsStr(value.toLower()));
    if (op == QLatin1String("exists"))
        return QStringLiteral("$input !== undefined && $input !== null");
    return QStringLiteral("false"); // 未知运算符（旧存档/手改 JSON）保守不成立
}

} // namespace

Clip* ConditionClipSection::boundClip() {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

const Clip* ConditionClipSection::boundClip() const {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

ConditionClipSection::ConditionClipSection(const ClipSectionContext& ctx,
                                           QWidget* parent)
    : QWidget(parent), ctx_(ctx) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto* box = new QGroupBox(tr("条件跳转"), this);
    auto* lay = new QVBoxLayout(box);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(6);

    hint_ = new QLabel(
        tr("类似 switch…case…default：状态地址取当前值（$input），自上而下"
           "首条成立的 JS 表达式即跳其目标；全部不成立走「未命中」。状态值"
           "由外部控制（OSC/HTTP/控件）写入。"), box);
    hint_->setObjectName("condHint");
    hint_->setStyleSheet(QStringLiteral("color:#888;"));
    hint_->setWordWrap(true);
    lay->addWidget(hint_);

    // ---- 状态地址（switch 判别子：单一共享观察地址，可手输）-------------------
    // 地址行独占一行（宽度全给输入框）；当前值为独立灰字行——两者同行会
    // 互相挤压（12-24 布局反馈：控件挤在一起）。
    auto* addr_row = new QHBoxLayout();
    addr_row->setSpacing(6);
    addr_row->addWidget(new QLabel(tr("状态地址"), box));
    addr_combo_ = new QComboBox(box);
    addr_combo_->setObjectName("condAddress");
    addr_combo_->setEditable(true);
    addr_combo_->setInsertPolicy(QComboBox::NoInsert);
    addr_combo_->setMinimumContentsLength(16);
    if (addr_combo_->lineEdit())
        addr_combo_->lineEdit()->setPlaceholderText(tr("状态地址"));
    addr_row->addWidget(addr_combo_, 1);
    lay->addLayout(addr_row);
    live_value_ = new QLabel(box);
    live_value_->setObjectName("condLive");
    live_value_->setStyleSheet(QStringLiteral("color:#888; font-size: 11px;"));
    lay->addWidget(live_value_);
    // 双通道写回：手输走 editTextChanged，下拉选中走 activated
    connect(addr_combo_, &QComboBox::editTextChanged, this, [this](const QString& t) {
        if (rebuilding_) return;
        address_ = t;
        onEdited();
    });
    connect(addr_combo_, &QComboBox::activated, this, [this](int) {
        if (rebuilding_ || !addr_combo_) return;
        address_ = addr_combo_->currentText();
        onEdited();
    });

    // ---- 条件行容器（每行 = JS 表达式 → 目标；全量重建）-----------------------
    rules_lay_ = new QVBoxLayout();
    rules_lay_->setContentsMargins(0, 0, 0, 0);
    rules_lay_->setSpacing(6);
    lay->addLayout(rules_lay_);

    // ---- 添加条件（case 追加）--------------------------------------------------
    add_btn_ = new QPushButton(tr("添加条件"), box);
    add_btn_->setObjectName("condAddRule");
    connect(add_btn_, &QPushButton::clicked, this, [this] {
        if (rebuilding_) return;
        rules_.append(RuleData{});
        rebuildRuleWidgets();
        onEdited();
    });
    lay->addWidget(add_btn_);

    // ---- default 兜底分支（全部条件不成立时生效）-------------------------------
    auto* default_row = new QHBoxLayout();
    default_row->setSpacing(6);
    default_row->addWidget(new QLabel(tr("未命中时跳转"), box));
    default_combo_ = new QComboBox(box);
    default_combo_->setObjectName("condDefault");
    connect(default_combo_, &QComboBox::activated, this, [this](int idx) {
        if (idx < 0 || rebuilding_) return;
        const QVariant usVar = default_combo_->itemData(idx);
        default_us_ = usVar.isValid() ? usVar.toLongLong() : -1;
        // 哨兵/回到起点不落名（marker 名唯一引用键；"Back to Start" 是
        // 内建项不是引用——落名会让活引用恢复逻辑误配）
        default_name_ = (idx >= 2) ? default_combo_->itemText(idx) : QString();
        syncDefaultTimeText();
        onEdited();
    });
    default_row->addWidget(default_combo_, 1);
    default_time_ = new QLabel(box);
    default_time_->setObjectName("condDefaultTime");
    default_time_->setStyleSheet(QStringLiteral("color:#888;"));
    default_row->addWidget(default_time_);
    lay->addLayout(default_row);

    root->addWidget(box);

    // ---- 预填（片段域 clip_data → 表单；空 = 预置一条空条件）-------------------
    if (const Clip* c = boundClip()) {
        applyJson(QString::fromStdString(c->clip_data));
    } else {
        rules_.append(RuleData{});
        rebuildRuleWidgets();
    }
    syncDefaultTimeText();
    refreshAddressCombo();
    refreshMarkerCombos();

    // ---- 轮询 diff 写回（仅可见时）--------------------------------------------
    poll_ = new QTimer(this);
    poll_->setInterval(800);
    // 每拍：先调和外部变更（撤销/重载/另一面板换血 clip_data 时必须优先采纳，
    // 旧面板状态严禁静默覆盖——条数在内容空的丢数据根因防御）→ 重灌地址/
    // 标记下拉（外部随时增删）→ 当前值显示 → diff 写回
    connect(poll_, &QTimer::timeout, this, [this] {
        reconcileFromClip();
        refreshAddressCombo();
        refreshMarkerCombos();
        onEdited();
    });
}

void ConditionClipSection::rebuildRuleWidgets() {
    rebuilding_ = true; // 期间屏蔽编辑写回（行信号在灌值后才连接，双保险）

    // 清旧行（deleteLater 防本轮槽调用栈内悬挂）
    for (const RuleWidgets& w : rule_widgets_) {
        if (w.row) w.row->deleteLater();
    }
    rule_widgets_.clear();
    while (rules_lay_ && rules_lay_->count() > 0) {
        QLayoutItem* it = rules_lay_->takeAt(0);
        delete it;
    }

    for (int i = 0; i < rules_.size(); ++i) {
        RuleWidgets w;
        // 每条 case = 一张 QGroupBox 卡片（12-24 用户定案：每条件独立卡片，
        // 标题"条件 n"标识序号）——卡内竖排两行：行1 = JS 表达式独占整行
        // （宽度全给表达式）+ 删除钮；行2 = → 目标下拉 + 时刻。
        w.row = new QGroupBox(tr("条件 %1").arg(i + 1), this);
        w.row->setObjectName(QString("condRule%1").arg(i));
        auto* v = new QVBoxLayout(w.row);
        v->setContentsMargins(6, 6, 6, 6);
        v->setSpacing(4);

        // 行1：JS 条件表达式（对齐 Condition 节点：单控件承载完整条件；
        // $input = 状态地址当前值）
        auto* r1 = new QHBoxLayout();
        r1->setContentsMargins(0, 0, 0, 0);
        r1->setSpacing(4);
        w.expr = new QLineEdit(w.row);
        w.expr->setObjectName(QString("condRule%1Expr").arg(i));
        w.expr->setPlaceholderText(tr("JS 表达式（如 $input > 5）"));
        w.expr->setToolTip(tr("JS 表达式：$input = 状态地址当前值，为真即命中"
                              "（如 $input > 5、$input == 'go'、"
                              "String($input).includes('x')）"));
        w.expr->setText(rules_[i].expr);
        r1->addWidget(w.expr, 1);

        w.del = new QToolButton(w.row);
        w.del->setObjectName(QString("condRule%1Del").arg(i));
        w.del->setText(QStringLiteral("\u00d7")); // ×（乘号字形，通用字体覆盖）
        w.del->setToolTip(tr("删除本条件"));
        w.del->setAutoRaise(true);
        r1->addWidget(w.del);
        v->addLayout(r1);

        // 行2：命中目标（活引用 marker 下拉 + 只读时刻；缩进与表达式对齐）
        auto* r2 = new QHBoxLayout();
        r2->setContentsMargins(0, 0, 0, 0);
        r2->setSpacing(4);
        auto* arrow = new QLabel(QStringLiteral("\u2192"), w.row); // →
        arrow->setStyleSheet(QStringLiteral("color:#888;"));
        r2->addWidget(arrow);

        w.target = new QComboBox(w.row);
        w.target->setObjectName(QString("condRule%1Target").arg(i));
        r2->addWidget(w.target, 1);

        w.time = new QLabel(w.row);
        w.time->setObjectName(QString("condRule%1Time").arg(i));
        w.time->setStyleSheet(QStringLiteral("color:#888; font-size: 11px;"));
        r2->addWidget(w.time);
        v->addLayout(r2);

        // ---- 连接（灌值完成后，用户编辑才写回 rules_）------------------------
        connect(w.expr, &QLineEdit::textChanged, this, [this, i](const QString& t) {
            if (i < 0 || i >= rules_.size() || rebuilding_) return;
            rules_[i].expr = t;
            onEdited();
        });
        connect(w.target, &QComboBox::activated, this,
                [this, i, target = w.target](int idx) {
            if (i < 0 || i >= rules_.size() || idx < 0 || rebuilding_ || !target)
                return;
            const QVariant usVar = target->itemData(idx);
            rules_[i].target_us  = usVar.isValid() ? usVar.toLongLong() : -1;
            rules_[i].target_name = (idx >= 2) ? target->itemText(idx) : QString();
            syncRuleTimeText(i);
            onEdited();
        });
        connect(w.del, &QToolButton::clicked, this, [this, i] {
            if (i < 0 || i >= rules_.size() || rebuilding_) return;
            rules_.removeAt(i);
            rebuildRuleWidgets();
            onEdited();
        });

        rules_lay_->addWidget(w.row); // 行必须进规则布局（漏=悬浮裁剪）

        rule_widgets_.append(w);
    }

    // 地址/当前值与目标下拉统一灌值（此刻 rules_ 已定、信号已接）
    rebuilding_ = false;
    refreshAddressCombo();
    refreshMarkerCombos();
}

void ConditionClipSection::refreshAddressCombo() {
    if (!addr_combo_ || !live_value_) return;
    const QString current = address_;
    {
        const QSignalBlocker b(addr_combo_);
        addr_combo_->clear();
        addr_combo_->addItem(QString()); // 首项 = 未设置（空地址 = 条件全不成立）
        const QStringList addrs = StatusContainer::instance()->addresses();
        for (const QString& a : addrs) addr_combo_->addItem(a);
        if (!current.isEmpty()) addr_combo_->setCurrentText(current);
    }
    // 当前值只读显示（排练时直读外部状态，验证条件配置）
    if (current.isEmpty()) {
        live_value_->setText(tr("当前值: （未设置观察地址）"));
    } else if (StatusContainer::instance()->contains(current)) {
        const StatusItem it = StatusContainer::instance()->last(current);
        live_value_->setText(tr("当前值: %1").arg(it.value.toString()));
    } else {
        live_value_->setText(tr("当前值: （尚未收到）"));
    }
}

void ConditionClipSection::fillMarkerCombo(QComboBox* combo,
                                           const QString& current_name,
                                           qint64& us_inout) const {
    // 现取宿主标记表（无 lookup/宿主未注入 = 空表，仅哨兵+回到起点项）
    std::vector<ms::Marker> markers;
    if (ctx_.marker_lookup) markers = ctx_.marker_lookup();
    combo->clear();
    combo->addItem(tr("不跳转（继续播放）"),
                   QVariant(static_cast<qlonglong>(kNoJumpSentinel)));
    combo->addItem(QStringLiteral("Back to Start"),
                   QVariant(static_cast<qlonglong>(0)));
    // 恢复：按引用名匹配 marker（活引用）；空名按 Us 判哨兵/回到起点
    int restore = current_name.isEmpty() ? (us_inout < 0 ? 0 : 1) : -1;
    int idx = 2;
    for (const auto& m : markers) {
        const QString name = QString::fromStdString(m.name);
        combo->addItem(name, QVariant(static_cast<qlonglong>(m.time_us)));
        if (!current_name.isEmpty() && name == current_name) {
            restore = idx;
            us_inout = m.time_us; // 活引用：marker 移位后快照跟随现值
        }
        ++idx;
    }
    combo->setCurrentIndex(restore < 0 ? 0 : restore);
    if (restore < 0 && !current_name.isEmpty()) {
        us_inout = -1; // 引用失效（marker 删除/改名）：回退哨兵，名保留兜底
    }
}

void ConditionClipSection::refreshMarkerCombos() {
    for (int i = 0; i < rule_widgets_.size(); ++i) {
        QComboBox* combo = rule_widgets_[i].target;
        if (!combo) continue;
        const QSignalBlocker b(combo);
        fillMarkerCombo(combo, rules_[i].target_name, rules_[i].target_us);
        syncRuleTimeText(i);
    }
    if (default_combo_) {
        const QSignalBlocker b(default_combo_);
        fillMarkerCombo(default_combo_, default_name_, default_us_);
        syncDefaultTimeText();
    }
}

void ConditionClipSection::syncRuleTimeText(int idx) {
    if (idx < 0 || idx >= rule_widgets_.size()) return;
    QLabel* t = rule_widgets_[idx].time;
    if (t) {
        const qint64 us = rules_[idx].target_us;
        t->setText(us < 0 ? QStringLiteral("-")
                          : QStringLiteral("%1 s").arg(us / 1e6, 0, 'f', 3));
    }
}

void ConditionClipSection::syncDefaultTimeText() {
    if (default_time_) {
        default_time_->setText(default_us_ < 0
            ? QStringLiteral("-")
            : QStringLiteral("%1 s").arg(default_us_ / 1e6, 0, 'f', 3));
    }
}

void ConditionClipSection::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    reconcileFromClip(); // 打开即采纳隐藏期间的外部变更（撤销/重载/另一面板）
    refreshAddressCombo(); // 打开即灌最新地址/标记表（期间外部可能增删过）
    refreshMarkerCombos();
    if (poll_) poll_->start();
}

void ConditionClipSection::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (poll_) poll_->stop();
    onEdited(); // 隐藏前把未落定的编辑冲掉
}

void ConditionClipSection::reconcileFromClip() {
    // 外部变更调和：工作副本 clip_data 与本面板快照不一致 = 被外部换血
    // （撤销 undoCheckpoint / 场景重载 / 另一面板写回），必须先采纳外部新
    // 值，严禁后续 onEdited 把过期面板状态静默写回（丢数据根因防御）。
    const Clip* c = boundClip();
    if (!c) return;
    const QString q = QString::fromStdString(c->clip_data);
    if (q == last_json_) return; // 与本面板快照一致 = 无外部变更
    // 焦点保护：用户正在表达式/地址输入框中编辑时暂缓采纳（防输入被外部
    // 值冲掉），焦点离开后下一拍自然对齐。仅挡输入型控件——下拉/按钮不在列。
    if (QWidget* fw = QApplication::focusWidget()) {
        for (const RuleWidgets& rw : rule_widgets_) {
            if (fw == rw.expr) return; // 表达式编辑中，暂缓采纳
        }
        if (addr_combo_ && addr_combo_->lineEdit()
            && addr_combo_->lineEdit()->isAncestorOf(fw)) return; // 地址编辑中
    }
    applyJson(q); // 采纳外部新值（含重建条件行 + 快照更新）
}

void ConditionClipSection::refreshFromClip(const ms::Clip* clip) {
    if (!clip) return;
    const QString q = QString::fromStdString(clip->clip_data);
    if (q == last_json_) return; // 与本面板快照一致 = 广播回声，免重灌
    applyJson(q);
}

QString ConditionClipSection::serialize() const {
    QJsonObject o;
    o["address"] = address_.trimmed(); // switch 判别子（单一共享观察地址）
    QJsonArray arr;
    for (const RuleData& r : rules_) {
        QJsonObject ro;
        ro["expr"]       = r.expr.trimmed();
        ro["targetUs"]   = static_cast<double>(r.target_us);
        ro["targetName"] = r.target_name;
        arr.append(ro);
    }
    o["rules"]       = arr;
    o["defaultUs"]   = static_cast<double>(default_us_);
    o["defaultName"] = default_name_;
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void ConditionClipSection::applyJson(const QString& q) {
    if (q.isEmpty()) { // 空串 = 默认（预置一条空条件 + default 不跳转）
        rules_.clear();
        rules_.append(RuleData{});
        address_.clear();
        default_us_ = -1;
        default_name_.clear();
        last_json_.clear();
        rebuildRuleWidgets();
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(q.toUtf8());
    if (!doc.isObject()) { // 非空但解析失败：保现值 + 留证 + 不动快照
        qWarning("condition: clip_data parse failed, keeping current values: %s",
                 q.left(120).toUtf8().constData());
        return;
    }
    const QJsonObject o = doc.object();

    // 共享观察地址：顶层 address（现行）优先；中间态 rules[i].address
    // 取首个非空提升；旧扁平 statusAddress 兜底。
    QString address;
    if (o.contains("address")) address = o["address"].toString();

    QVector<RuleData> parsed;
    const QJsonValue rules_v = o["rules"];
    if (rules_v.isArray()) {
        for (const QJsonValue& rv : rules_v.toArray()) {
            if (!rv.isObject()) continue;
            const QJsonObject ro = rv.toObject();
            RuleData r;
            // v4：expr 直读；v3（op+value 同域）：组装等义 JS 表达式
            if (ro.contains("expr")) {
                r.expr = ro["expr"].toString();
            } else {
                r.expr = conditionExprFromOpValue(
                    ro["op"].toString(QStringLiteral("==")),
                    ro["value"].toString());
            }
            r.target_us   = static_cast<qint64>(ro["targetUs"].toDouble(-1.0));
            r.target_name = ro["targetName"].toString();
            parsed.append(r);
            // 中间态多规则域（每规则带 address）：取首个非空提升为共享地址
            if (address.isEmpty())
                address = ro["address"].toString();
        }
    } else if (o.contains("statusAddress")) {
        // 旧单条件扁平域迁移（value 原为 double——转文本再组装表达式）
        RuleData r;
        const QJsonValue vv = o["value"];
        const QString vv_text = vv.isString()
            ? vv.toString()
            : QString::number(vv.toDouble(0.0), 'g', 15);
        r.expr        = conditionExprFromOpValue(
            o["op"].toString(QStringLiteral("==")), vv_text);
        r.target_us   = static_cast<qint64>(o["metUs"].toDouble(-1.0));
        r.target_name = o["metName"].toString();
        parsed.append(r);
        address = o["statusAddress"].toString();
        // 旧未达成分支 → default 兜底分支
        default_us_   = static_cast<qint64>(o["missUs"].toDouble(-1.0));
        default_name_ = o["missName"].toString();
    } else {
        default_us_ = -1;
        default_name_.clear();
    }
    if (o.contains("defaultUs")) {
        default_us_   = static_cast<qint64>(o["defaultUs"].toDouble(-1.0));
        default_name_ = o["defaultName"].toString();
    }
    address_   = address.trimmed();
    rules_     = parsed;
    last_json_ = q; // 成功才更新快照（赋值必须在解析验证之后——三态铁律）
    rebuildRuleWidgets(); // 重建条件行 + 下拉灌值 + 时刻显示
}

void ConditionClipSection::onEdited() {
    if (rebuilding_) return;
    Clip* c = boundClip();
    if (!c) return;
    const QString now = serialize();
    if (now == last_json_) return; // 无变化
    c->clip_data = now.toStdString();
    last_json_ = now;
    if (ctx_.on_edited) ctx_.on_edited(); // 宿主落定：sceneEdited + 广播
}

} // namespace ms
