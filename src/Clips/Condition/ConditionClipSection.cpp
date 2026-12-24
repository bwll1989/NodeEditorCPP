// ============================================================================
//  ConditionClipSection 实现 —— switch…case…default 条件跳转（用户定案 UI）
//
//  交互约定（2026-12-24 多规则化→同日按用户定案去卡片化）：
//    * 结构 = 单一状态地址（switch 判别子，StatusContainer 现值）+ N 条
//      条件行（case：运算符+比较值→各自目标）+ default 兜底行；自上而下
//      首条成立者生效跳其目标；全部不成立走 default（未命中，原 miss 语义）；
//      目标 <0 = 不跳转直行；
//    * 条件支持文本：value 统一文本承载（==/!= 数值优先，文本忽略大小写）；
//    * 写回 = 800ms 轮询 diff（可见时）；三态解析范式（空串=默认/解析
//      失败=保现值+qWarning/成功才动快照）；
//    * 目标下拉首项 = 不跳转（data=-1 哨兵），次项 = 回到起点（0），
//      其后 = 宿主标记（活引用：按名现查现值；引用失效回退哨兵）；
//      哨兵/回到起点不落引用名（内建项不是 marker 引用）；
//    * 条件行增删 = 全量重建（编辑信号在灌值后才连接，天然防回环）；
//      行容器必须 rules_lay_->addWidget(...)（漏=悬浮裁剪，12-24 实证）。
// ============================================================================

#include "ConditionClipSection.hpp"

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
    lay->setSpacing(4);

    hint_ = new QLabel(
        tr("类似 switch…case…default：状态地址取当前值，自上而下首条成立的"
           "条件即跳其目标；全部不成立走「未命中」。状态值由外部控制"
           "（OSC/HTTP/控件）写入。"), box);
    hint_->setObjectName("condHint");
    hint_->setStyleSheet(QStringLiteral("color:#888;"));
    hint_->setWordWrap(true);
    lay->addWidget(hint_);

    // ---- 状态地址（switch 判别子：单一共享观察地址，可手输）-------------------
    auto* addr_row = new QHBoxLayout();
    addr_row->setSpacing(4);
    addr_row->addWidget(new QLabel(tr("状态地址"), box));
    addr_combo_ = new QComboBox(box);
    addr_combo_->setObjectName("condAddress");
    addr_combo_->setEditable(true);
    addr_combo_->setInsertPolicy(QComboBox::NoInsert);
    addr_combo_->setMinimumContentsLength(16);
    if (addr_combo_->lineEdit())
        addr_combo_->lineEdit()->setPlaceholderText(tr("状态地址"));
    addr_row->addWidget(addr_combo_, 1);
    live_value_ = new QLabel(box);
    live_value_->setObjectName("condLive");
    live_value_->setStyleSheet(QStringLiteral("color:#888; font-size: 11px;"));
    addr_row->addWidget(live_value_);
    lay->addLayout(addr_row);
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

    // ---- 条件行容器（每行 = 运算符+比较值 → 目标；全量重建）-------------------
    rules_lay_ = new QVBoxLayout();
    rules_lay_->setContentsMargins(0, 0, 0, 0);
    rules_lay_->setSpacing(4);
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
    default_row->setSpacing(4);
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
    // 每拍：重灌地址/标记下拉（外部随时增删）+ 当前值显示 + diff 写回
    connect(poll_, &QTimer::timeout, this, [this] {
        refreshAddressCombo();
        refreshMarkerCombos();
        onEdited();
    });
}

void ConditionClipSection::fillOpCombo(QComboBox* combo) const {
    if (!combo) return;
    combo->clear();
    // itemData 存协议字面（clip_data.rules[i].op），text 走翻译
    combo->addItem(QStringLiteral("=="),  QStringLiteral("=="));
    combo->addItem(QStringLiteral("!="),  QStringLiteral("!="));
    combo->addItem(QStringLiteral(">"),   QStringLiteral(">"));
    combo->addItem(QStringLiteral(">="),  QStringLiteral(">="));
    combo->addItem(QStringLiteral("<"),   QStringLiteral("<"));
    combo->addItem(QStringLiteral("<="),  QStringLiteral("<="));
    combo->addItem(tr("包含"),     QStringLiteral("contains"));
    combo->addItem(tr("不包含"),   QStringLiteral("notcontains"));
    combo->addItem(tr("开头为"),   QStringLiteral("startsWith"));
    combo->addItem(tr("结尾为"),   QStringLiteral("endsWith"));
    combo->addItem(tr("存在（地址已写入）"), QStringLiteral("exists"));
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
        w.row = new QWidget(this);
        w.row->setObjectName(QString("condRule%1").arg(i));
        auto* h = new QHBoxLayout(w.row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(4);

        // 运算符
        w.op = new QComboBox(w.row);
        w.op->setObjectName(QString("condRule%1Op").arg(i));
        fillOpCombo(w.op);
        for (int k = 0; k < w.op->count(); ++k) {
            if (w.op->itemData(k).toString() == rules_[i].op) {
                w.op->setCurrentIndex(k);
                break;
            }
        }
        h->addWidget(w.op);

        // 比较值（文本框——数值与文本条件同一入口）
        w.value = new QLineEdit(w.row);
        w.value->setObjectName(QString("condRule%1Value").arg(i));
        w.value->setPlaceholderText(tr("数值或文本"));
        w.value->setToolTip(tr("比较目标：数值或文本（==/!= 数值优先，"
                               "文本忽略大小写）"));
        w.value->setText(rules_[i].value);
        h->addWidget(w.value, 1);

        // 成立目标（活引用 marker 下拉 + 只读时刻）
        auto* arrow = new QLabel(QStringLiteral("\u2192"), w.row); // →
        arrow->setStyleSheet(QStringLiteral("color:#888;"));
        h->addWidget(arrow);

        w.target = new QComboBox(w.row);
        w.target->setObjectName(QString("condRule%1Target").arg(i));
        h->addWidget(w.target, 2);

        w.time = new QLabel(w.row);
        w.time->setObjectName(QString("condRule%1Time").arg(i));
        w.time->setStyleSheet(QStringLiteral("color:#888;"));
        h->addWidget(w.time);

        w.del = new QToolButton(w.row);
        w.del->setObjectName(QString("condRule%1Del").arg(i));
        w.del->setText(QStringLiteral("\u00d7")); // ×（乘号字形，通用字体覆盖）
        w.del->setToolTip(tr("删除本条件"));
        w.del->setAutoRaise(true);
        h->addWidget(w.del);

        // ---- 连接（灌值完成后，用户编辑才写回 rules_）------------------------
        if (w.op) {
            connect(w.op, &QComboBox::activated, this,
                    [this, i, op = w.op](int idx) {
                if (i < 0 || i >= rules_.size() || rebuilding_ || !op) return;
                rules_[i].op = op->itemData(idx).toString();
                syncValueEnabled(i);
                onEdited();
            });
        }
        connect(w.value, &QLineEdit::textChanged, this, [this, i](const QString& t) {
            if (i < 0 || i >= rules_.size() || rebuilding_) return;
            rules_[i].value = t;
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

        rule_widgets_.append(w); // 先入表再校 exists 置灰（内部按表取控件）
        syncValueEnabled(i);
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

void ConditionClipSection::syncValueEnabled(int idx) {
    if (idx < 0 || idx >= rule_widgets_.size()) return;
    const RuleWidgets& w = rule_widgets_[idx];
    if (w.value && w.op) {
        w.value->setEnabled(w.op->currentData().toString()
                            != QLatin1String("exists"));
    }
}

void ConditionClipSection::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    refreshAddressCombo(); // 打开即灌最新地址/标记表（期间外部可能增删过）
    refreshMarkerCombos();
    if (poll_) poll_->start();
}

void ConditionClipSection::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (poll_) poll_->stop();
    onEdited(); // 隐藏前把未落定的编辑冲掉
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
        ro["op"]         = r.op;
        ro["value"]      = r.value.trimmed();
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
            r.op          = ro["op"].toString(QStringLiteral("=="));
            r.value       = ro["value"].toString();
            r.target_us   = static_cast<qint64>(ro["targetUs"].toDouble(-1.0));
            r.target_name = ro["targetName"].toString();
            parsed.append(r);
            // 中间态多规则域（每规则带 address）：取首个非空提升为共享地址
            if (address.isEmpty())
                address = ro["address"].toString();
        }
    } else if (o.contains("statusAddress")) {
        // 旧单条件扁平域迁移（value 原为 double——转文本统一存取）
        RuleData r;
        r.op = o["op"].toString(QStringLiteral("=="));
        const QJsonValue vv = o["value"];
        r.value      = vv.isString() ? vv.toString()
                                     : QString::number(vv.toDouble(0.0), 'g', 15);
        r.target_us  = static_cast<qint64>(o["metUs"].toDouble(-1.0));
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
