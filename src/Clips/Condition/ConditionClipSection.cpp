// ============================================================================
//  ConditionClipSection 实现 —— 多规则条件表（lookUp 同款「首条命中」语义）
//
//  交互约定（2026-12-24 多规则化，与 JumpClipSection 同源写回策略）：
//    * 规则表自上而下逐条求值，首条成立者生效跳其目标；全部不成立走
//      「未命中」默认分支（原 miss 语义）；目标 <0 = 不跳转直行；
//    * 写回 = 800ms 轮询 diff（可见时）；三态解析范式（空串=默认/解析
//      失败=保现值+qWarning/成功才动快照）；
//    * 目标下拉首项 = 不跳转（data=-1 哨兵），次项 = 回到起点（0），
//      其后 = 宿主标记（活引用：按名现查现值；引用失效回退哨兵）；
//    * 规则增删 = 卡片全量重建（编辑信号在灌值后才连接，天然防回环）。
// ============================================================================

#include "ConditionClipSection.hpp"

#include <QComboBox>
#include <QFrame>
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
        tr("播放头到达本点自上而下逐条判定：首条成立的规则即跳其目标；"
           "全部不成立走「未命中」。状态值由外部控制（OSC/HTTP/控件）写入。"), box);
    hint_->setObjectName("condHint");
    hint_->setStyleSheet(QStringLiteral("color:#888;"));
    hint_->setWordWrap(true);
    lay->addWidget(hint_);

    // ---- 规则卡片容器（每卡 = 地址 + 运算符/比较值 + 成立目标）----------------
    // 卡片由 rebuildRuleWidgets() 按 rules_ 全量重建（结构增删走重建）。
    rules_lay_ = new QVBoxLayout();
    rules_lay_->setContentsMargins(0, 0, 0, 0);
    rules_lay_->setSpacing(4);
    lay->addLayout(rules_lay_);

    // ---- 添加规则 --------------------------------------------------------------
    add_btn_ = new QPushButton(tr("添加条件"), box);
    add_btn_->setObjectName("condAddRule");
    connect(add_btn_, &QPushButton::clicked, this, [this] {
        if (rebuilding_) return;
        rules_.append(RuleData{});
        rebuildRuleWidgets();
        onEdited();
    });
    lay->addWidget(add_btn_);

    // ---- 未命中默认分支（全部规则不成立时生效）---------------------------------
    auto* default_row = new QHBoxLayout();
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

    // ---- 预填（片段域 clip_data → 表单；空 = 预置一条空规则）-------------------
    if (const Clip* c = boundClip()) {
        applyJson(QString::fromStdString(c->clip_data));
    } else {
        rules_.append(RuleData{});
        rebuildRuleWidgets();
    }
    syncDefaultTimeText();
    refreshAllAddresses();
    refreshMarkerCombos();

    // ---- 轮询 diff 写回（仅可见时）--------------------------------------------
    poll_ = new QTimer(this);
    poll_->setInterval(800);
    // 每拍：重灌地址/标记下拉（外部随时增删）+ 当前值显示 + diff 写回
    connect(poll_, &QTimer::timeout, this, [this] {
        refreshAllAddresses();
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
    rebuilding_ = true; // 期间屏蔽编辑写回（卡片信号在灌值后才连接，双保险）

    // 清旧卡（deleteLater 防本轮槽调用栈内悬挂）
    for (const RuleWidgets& w : rule_widgets_) {
        if (w.card) w.card->deleteLater();
    }
    rule_widgets_.clear();
    while (rules_lay_ && rules_lay_->count() > 0) {
        QLayoutItem* it = rules_lay_->takeAt(0);
        delete it;
    }

    for (int i = 0; i < rules_.size(); ++i) {
        RuleWidgets w;
        w.card = new QFrame(this);
        w.card->setObjectName(QString("condRule%1").arg(i));
        w.card->setFrameShape(QFrame::StyledPanel);
        auto* v = new QVBoxLayout(w.card);
        v->setContentsMargins(4, 4, 4, 4);
        v->setSpacing(2);

        // 行1：观察地址（可编辑下拉）+ 删除本规则
        w.addr = new QComboBox(w.card);
        w.addr->setObjectName(QString("condRule%1Addr").arg(i));
        w.addr->setEditable(true);
        w.addr->setInsertPolicy(QComboBox::NoInsert);
        w.addr->setMinimumContentsLength(16);
        if (w.addr->lineEdit())
            w.addr->lineEdit()->setPlaceholderText(tr("状态地址"));
        w.addr->setCurrentText(rules_[i].address); // 灌值先于连接（防回环）
        auto* row1 = new QHBoxLayout();
        row1->setSpacing(4);
        row1->addWidget(w.addr, 1);
        w.del = new QToolButton(w.card);
        w.del->setObjectName(QString("condRule%1Del").arg(i));
        w.del->setText(QStringLiteral("\u00d7")); // ×（乘号字形，通用字体覆盖）
        w.del->setToolTip(tr("删除本规则"));
        w.del->setAutoRaise(true);
        row1->addWidget(w.del);
        v->addLayout(row1);

        // 行2：运算符 + 比较值（文本框——数值与文本条件同一入口）
        w.op = new QComboBox(w.card);
        w.op->setObjectName(QString("condRule%1Op").arg(i));
        fillOpCombo(w.op);
        for (int k = 0; k < w.op->count(); ++k) {
            if (w.op->itemData(k).toString() == rules_[i].op) {
                w.op->setCurrentIndex(k);
                break;
            }
        }
        w.value = new QLineEdit(w.card);
        w.value->setObjectName(QString("condRule%1Value").arg(i));
        w.value->setPlaceholderText(tr("数值或文本"));
        w.value->setToolTip(tr("比较目标：数值或文本（==/!= 数值优先，"
                               "文本忽略大小写）"));
        w.value->setText(rules_[i].value);
        auto* row2 = new QHBoxLayout();
        row2->setSpacing(4);
        row2->addWidget(w.op);
        row2->addWidget(w.value, 1);
        v->addLayout(row2);

        // 行3：成立目标（活引用 marker 下拉 + 只读时刻）
        w.target = new QComboBox(w.card);
        w.target->setObjectName(QString("condRule%1Target").arg(i));
        w.time = new QLabel(w.card);
        w.time->setObjectName(QString("condRule%1Time").arg(i));
        w.time->setStyleSheet(QStringLiteral("color:#888;"));
        auto* row3 = new QHBoxLayout();
        row3->setSpacing(4);
        row3->addWidget(new QLabel(tr("成立时跳转"), w.card));
        row3->addWidget(w.target, 1);
        row3->addWidget(w.time);
        v->addLayout(row3);

        // 当前值只读显示（每拍轮询刷新——排练时直读外部状态）
        w.live = new QLabel(w.card);
        w.live->setObjectName(QString("condRule%1Live").arg(i));
        w.live->setStyleSheet(QStringLiteral("color:#888; font-size: 11px;"));
        v->addWidget(w.live);

        // ---- 连接（灌值完成后，用户编辑才写回 rules_）------------------------
        connect(w.addr, &QComboBox::editTextChanged, this, [this, i](const QString& t) {
            if (i < 0 || i >= rules_.size() || rebuilding_) return;
            rules_[i].address = t;
            onEdited();
        });
        connect(w.addr, &QComboBox::activated, this, [this, i, addr = w.addr](int) {
            if (i < 0 || i >= rules_.size() || rebuilding_ || !addr) return;
            rules_[i].address = addr->currentText();
            onEdited();
        });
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

        rules_lay_->addWidget(w.card); // 卡片必须进规则布局（漏=悬浮裁剪）

        rule_widgets_.append(w); // 先入表再校 exists 置灰（内部按表取控件）
        syncValueEnabled(i);
    }

    // 地址/当前值与目标下拉统一灌值（此刻 rules_ 已定、信号已接）
    rebuilding_ = false;
    refreshAllAddresses();
    refreshMarkerCombos();
}

void ConditionClipSection::refreshRuleAddress(int idx) {
    if (idx < 0 || idx >= rule_widgets_.size()) return;
    QComboBox* combo = rule_widgets_[idx].addr;
    QLabel* live     = rule_widgets_[idx].live;
    if (!combo || !live) return;
    const QString current = rules_[idx].address;
    {
        const QSignalBlocker b(combo);
        combo->clear();
        combo->addItem(QString()); // 首项 = 未设置（空地址 = 条件恒不成立）
        const QStringList addrs = StatusContainer::instance()->addresses();
        for (const QString& a : addrs) combo->addItem(a);
        if (!current.isEmpty()) combo->setCurrentText(current);
    }
    // 当前值只读显示（排练时直读外部状态，验证条件配置）
    if (current.isEmpty()) {
        live->setText(tr("当前值: （未设置观察地址）"));
    } else if (StatusContainer::instance()->contains(current)) {
        const StatusItem it = StatusContainer::instance()->last(current);
        live->setText(tr("当前值: %1").arg(it.value.toString()));
    } else {
        live->setText(tr("当前值: （尚未收到）"));
    }
}

void ConditionClipSection::refreshAllAddresses() {
    for (int i = 0; i < rule_widgets_.size(); ++i) refreshRuleAddress(i);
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
    refreshAllAddresses(); // 打开即灌最新地址/标记表（期间外部可能增删过）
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
    QJsonArray arr;
    for (const RuleData& r : rules_) {
        QJsonObject ro;
        ro["address"]    = r.address.trimmed();
        ro["op"]         = r.op;
        ro["value"]      = r.value.trimmed();
        ro["targetUs"]   = static_cast<double>(r.target_us);
        ro["targetName"] = r.target_name;
        arr.append(ro);
    }
    o["rules"]      = arr;
    o["defaultUs"]   = static_cast<double>(default_us_);
    o["defaultName"] = default_name_;
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void ConditionClipSection::applyJson(const QString& q) {
    if (q.isEmpty()) { // 空串 = 默认（预置一条空规则 + 未命中不跳转）
        rules_.clear();
        rules_.append(RuleData{});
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
    QVector<RuleData> parsed;
    const QJsonValue rules_v = o["rules"];
    if (rules_v.isArray()) {
        for (const QJsonValue& rv : rules_v.toArray()) {
            if (!rv.isObject()) continue;
            const QJsonObject ro = rv.toObject();
            RuleData r;
            r.address     = ro["address"].toString();
            r.op          = ro["op"].toString(QStringLiteral("=="));
            r.value       = ro["value"].toString();
            r.target_us   = static_cast<qint64>(ro["targetUs"].toDouble(-1.0));
            r.target_name = ro["targetName"].toString();
            parsed.append(r);
        }
    } else if (o.contains("statusAddress")) {
        // 旧单条件扁平域迁移（value 原为 double——转文本统一存取）
        RuleData r;
        r.address    = o["statusAddress"].toString();
        r.op         = o["op"].toString(QStringLiteral("=="));
        const QJsonValue vv = o["value"];
        r.value      = vv.isString() ? vv.toString()
                                     : QString::number(vv.toDouble(0.0), 'g', 15);
        r.target_us  = static_cast<qint64>(o["metUs"].toDouble(-1.0));
        r.target_name = o["metName"].toString();
        parsed.append(r);
        // 旧未达成分支 → 未命中默认分支
        default_us_  = static_cast<qint64>(o["missUs"].toDouble(-1.0));
        default_name_ = o["missName"].toString();
    } else {
        default_us_  = -1;
        default_name_.clear();
    }
    if (o.contains("defaultUs")) {
        default_us_ = static_cast<qint64>(o["defaultUs"].toDouble(-1.0));
        default_name_ = o["defaultName"].toString();
    }
    rules_   = parsed;
    last_json_ = q; // 成功才更新快照（赋值必须在解析验证之后——三态铁律）
    rebuildRuleWidgets(); // 重建卡片 + 下拉灌值 + 时刻显示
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
