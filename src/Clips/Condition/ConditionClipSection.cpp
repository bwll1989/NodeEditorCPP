// ============================================================================
//  ConditionClipSection 实现 —— 条件 + 双分支目标表单
//
//  交互约定（与 JumpClipSection 同源，写回目标为片段域 clip_data）：
//    * 写回 = 800ms 轮询 diff（可见时）；三态解析范式（空串=默认/解析
//      失败=保现值+qWarning/成功才动快照）；
//    * 双分支目标下拉首项 = 不跳转（data=-1 哨兵），次项 = 回到起点
//      （0），其后 = 宿主标记（活引用：按名现查现值）。
// ============================================================================

#include "ConditionClipSection.hpp"

#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QSignalBlocker>
#include <QDoubleSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include "Common/Devices/StatusContainer/StatusContainer.h" // addresses()/last()

namespace ms {

namespace {

/// 分支"不跳转（继续播放）"哨兵值（下拉 data 与 clip_data.metUs/missUs 同源）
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
        tr("播放头到达本点按状态值判定：成立跳「达成目标」，不成立跳"
           "「未达成目标」。状态值由外部控制（OSC/HTTP/控件）写入。"), box);
    hint_->setObjectName("condHint");
    hint_->setStyleSheet(QStringLiteral("color:#888;"));
    hint_->setWordWrap(true);
    lay->addWidget(hint_);

    // ---- 观察地址（可编辑下拉：现有地址快捷选 + 手输新地址）-------------------
    // 数据源 StatusContainer::addresses()（800ms 轮询重灌——外部控制随时
    // 写入新地址）；手输地址直接可用（下拉列表没有的键入即可）。
    auto* addr_row = new QHBoxLayout();
    addr_row->addWidget(new QLabel(tr("状态地址"), box));
    addr_combo_ = new QComboBox(box);
    addr_combo_->setObjectName("condAddress");
    addr_combo_->setEditable(true);                  // 新地址可直接键入
    addr_combo_->setInsertPolicy(QComboBox::NoInsert); // 键入不污染列表
    addr_combo_->setMinimumContentsLength(20);
    connect(addr_combo_, &QComboBox::editTextChanged, this,
            [this](const QString&) { onEdited(); });
    connect(addr_combo_, &QComboBox::activated, this,
            [this](int) { onEdited(); });
    addr_row->addWidget(addr_combo_, 1);
    lay->addLayout(addr_row);

    // 当前值只读显示（每拍轮询刷新——排练时直读外部状态）
    live_value_ = new QLabel(box);
    live_value_->setObjectName("condLive");
    live_value_->setStyleSheet(QStringLiteral("color:#888; font-size: 11px;"));
    lay->addWidget(live_value_);

    // ---- 条件（运算符 + 数值）--------------------------------------------------
    auto* op_row = new QHBoxLayout();
    op_row->addWidget(new QLabel(tr("条件"), box));
    op_combo_ = new QComboBox(box);
    op_combo_->setObjectName("condOp");
    // itemData 存协议字面（clip_data.op），text 走翻译
    op_combo_->addItem(QStringLiteral("=="),  QStringLiteral("=="));
    op_combo_->addItem(QStringLiteral("!="),  QStringLiteral("!="));
    op_combo_->addItem(QStringLiteral(">"),   QStringLiteral(">"));
    op_combo_->addItem(QStringLiteral(">="),  QStringLiteral(">="));
    op_combo_->addItem(QStringLiteral("<"),   QStringLiteral("<"));
    op_combo_->addItem(QStringLiteral("<="),  QStringLiteral("<="));
    op_combo_->addItem(tr("存在（地址已写入）"), QStringLiteral("exists"));
    connect(op_combo_, &QComboBox::activated, this, [this](int) {
        syncValueEnabled();
        onEdited();
    });
    op_row->addWidget(op_combo_);
    value_spin_ = new QDoubleSpinBox(box);
    value_spin_->setObjectName("condValue");
    value_spin_->setRange(-1e9, 1e9);
    value_spin_->setDecimals(3);
    value_spin_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    value_spin_->setToolTip(tr("与状态值比较的目标数值"));
    op_row->addWidget(value_spin_, 1);
    lay->addLayout(op_row);

    // ---- 达成分支目标（活引用 marker 下拉 + 只读时刻）--------------------------
    auto* met_row = new QHBoxLayout();
    met_row->addWidget(new QLabel(tr("达成时跳转"), box));
    met_combo_ = new QComboBox(box);
    met_combo_->setObjectName("condMet");
    connect(met_combo_, &QComboBox::activated, this, [this](int idx) {
        if (idx < 0) return;
        const QVariant usVar = met_combo_->itemData(idx);
        met_us_   = usVar.isValid() ? usVar.toLongLong() : -1;
        met_name_ = (idx == 0) ? QString() : met_combo_->itemText(idx);
        syncBranchTimeText();
        onEdited(); // 快照写盘（metUs/metName 已随所选落定）
    });
    met_row->addWidget(met_combo_, 1);
    met_time_ = new QLabel(box);
    met_time_->setObjectName("condMetTime");
    met_time_->setStyleSheet(QStringLiteral("color:#888;"));
    met_row->addWidget(met_time_);
    lay->addLayout(met_row);

    // ---- 未达成分支目标 --------------------------------------------------------
    auto* miss_row = new QHBoxLayout();
    miss_row->addWidget(new QLabel(tr("未达成时跳"), box));
    miss_combo_ = new QComboBox(box);
    miss_combo_->setObjectName("condMiss");
    connect(miss_combo_, &QComboBox::activated, this, [this](int idx) {
        if (idx < 0) return;
        const QVariant usVar = miss_combo_->itemData(idx);
        miss_us_  = usVar.isValid() ? usVar.toLongLong() : -1;
        miss_name_ = (idx == 0) ? QString() : miss_combo_->itemText(idx);
        syncBranchTimeText();
        onEdited();
    });
    miss_row->addWidget(miss_combo_, 1);
    miss_time_ = new QLabel(box);
    miss_time_->setObjectName("condMissTime");
    miss_time_->setStyleSheet(QStringLiteral("color:#888;"));
    miss_row->addWidget(miss_time_);
    lay->addLayout(miss_row);

    root->addWidget(box);

    // ---- 预填（片段域 clip_data → 表单）--------------------------------------
    if (const Clip* c = boundClip()) applyJson(QString::fromStdString(c->clip_data));
    syncValueEnabled();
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

void ConditionClipSection::refreshAddressCombo() {
    if (!addr_combo_) return;
    const QString current = addr_combo_->currentText();
    const QSignalBlocker b(addr_combo_);
    addr_combo_->clear();
    addr_combo_->addItem(QString()); // 首项 = 未设置（空地址 = 条件恒不成立）
    const QStringList addrs = StatusContainer::instance()->addresses();
    for (const QString& a : addrs) addr_combo_->addItem(a);
    if (!current.isEmpty()) addr_combo_->setCurrentText(current);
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

void ConditionClipSection::refreshMarkerCombos() {
    // 现取宿主标记表（无 lookup/宿主未注入 = 空表，仅哨兵+回到起点项）
    std::vector<ms::Marker> markers;
    if (ctx_.marker_lookup) markers = ctx_.marker_lookup();
    // 分支恢复：按引用名匹配；空名时按 Us 判哨兵(0 项)或回到起点(1 项)
    const QSignalBlocker b1(met_combo_);
    {
        const QString current = met_name_;
        met_combo_->clear();
        met_combo_->addItem(tr("不跳转（继续播放）"),
                            QVariant(static_cast<qlonglong>(kNoJumpSentinel)));
        met_combo_->addItem(QStringLiteral("Back to Start"),
                            QVariant(static_cast<qlonglong>(0)));
        int restore = current.isEmpty() ? (met_us_ < 0 ? 0 : 1) : -1;
        int idx = 2;
        for (const auto& m : markers) {
            const QString name = QString::fromStdString(m.name);
            met_combo_->addItem(name,
                                QVariant(static_cast<qlonglong>(m.time_us)));
            if (!current.isEmpty() && name == current) {
                restore = idx;
                met_us_ = m.time_us; // 活引用：marker 移位后快照跟随现值
            }
            ++idx;
        }
        met_combo_->setCurrentIndex(restore < 0 ? 0 : restore);
        if (restore < 0 && !current.isEmpty()) {
            // 引用失效（marker 删除/改名）：显示哨兵，met_name_ 保留兜底
            met_us_ = -1;
        }
    }
    {
        const QSignalBlocker b2(miss_combo_);
        const QString current = miss_name_;
        miss_combo_->clear();
        miss_combo_->addItem(tr("不跳转（继续播放）"),
                             QVariant(static_cast<qlonglong>(kNoJumpSentinel)));
        miss_combo_->addItem(QStringLiteral("Back to Start"),
                             QVariant(static_cast<qlonglong>(0)));
        int restore = current.isEmpty() ? (miss_us_ < 0 ? 0 : 1) : -1;
        int idx = 2;
        for (const auto& m : markers) {
            const QString name = QString::fromStdString(m.name);
            miss_combo_->addItem(name,
                                 QVariant(static_cast<qlonglong>(m.time_us)));
            if (!current.isEmpty() && name == current) {
                restore = idx;
                miss_us_ = m.time_us; // 活引用：快照跟随现值
            }
            ++idx;
        }
        miss_combo_->setCurrentIndex(restore < 0 ? 0 : restore);
        if (restore < 0 && !current.isEmpty()) miss_us_ = -1;
    }
    syncBranchTimeText();
}

void ConditionClipSection::syncBranchTimeText() {
    if (met_time_) {
        met_time_->setText(met_us_ < 0
            ? QStringLiteral("-")
            : QStringLiteral("%1 s").arg(met_us_ / 1e6, 0, 'f', 3));
    }
    if (miss_time_) {
        miss_time_->setText(miss_us_ < 0
            ? QStringLiteral("-")
            : QStringLiteral("%1 s").arg(miss_us_ / 1e6, 0, 'f', 3));
    }
}

void ConditionClipSection::syncValueEnabled() {
    if (value_spin_ && op_combo_)
        value_spin_->setEnabled(
            op_combo_->currentData().toString() != QLatin1String("exists"));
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
    applyJson(QString::fromStdString(clip->clip_data));
    refreshMarkerCombos(); // 下拉按新快照恢复（含活引用时刻显示）
}

QString ConditionClipSection::serialize() const {
    QJsonObject o;
    o["statusAddress"] = addr_combo_ ? addr_combo_->currentText().trimmed()
                                     : QString();
    o["op"]    = op_combo_ ? op_combo_->currentData().toString()
                           : QStringLiteral("==");
    o["value"] = value_spin_ ? value_spin_->value() : 0.0;
    o["metUs"]   = static_cast<double>(met_us_);
    o["metName"] = met_name_;
    o["missUs"]   = static_cast<double>(miss_us_);
    o["missName"] = miss_name_;
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void ConditionClipSection::applyJson(const QString& q) {
    if (q.isEmpty()) { // 空串 = 默认（双分支不跳转）
        met_us_ = -1;  miss_us_ = -1;
        met_name_.clear(); miss_name_.clear();
        last_json_.clear();
        refreshMarkerCombos();
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(q.toUtf8());
    if (!doc.isObject()) { // 非空但解析失败：保现值 + 留证 + 不动快照
        qWarning("condition: clip_data parse failed, keeping current values: %s",
                 q.left(120).toUtf8().constData());
        return;
    }
    const QJsonObject o = doc.object();
    met_us_    = static_cast<qint64>(o["metUs"].toDouble(-1.0));
    met_name_  = o["metName"].toString();
    miss_us_   = static_cast<qint64>(o["missUs"].toDouble(-1.0));
    miss_name_ = o["missName"].toString();
    last_json_ = q; // 成功才更新快照（赋值必须在解析验证之后——三态铁律）
    // 控件回灌（QSignalBlocker 防回环——灌值不触发写回）
    {
        const QSignalBlocker b(addr_combo_);
        addr_combo_->setCurrentText(o["statusAddress"].toString());
    }
    const QString op = o["op"].toString(QStringLiteral("=="));
    for (int i = 0; i < op_combo_->count(); ++i) {
        if (op_combo_->itemData(i).toString() == op) {
            const QSignalBlocker b2(op_combo_);
            op_combo_->setCurrentIndex(i);
            break;
        }
    }
    syncValueEnabled();
    value_spin_->setValue(o["value"].toDouble(0.0));
    refreshMarkerCombos(); // 双分支下拉按引用名恢复 + 时刻显示
}

void ConditionClipSection::onEdited() {
    Clip* c = boundClip();
    if (!c) return;
    const QString now = serialize();
    if (now == last_json_) return; // 无变化
    c->clip_data = now.toStdString();
    last_json_ = now;
    if (ctx_.on_edited) ctx_.on_edited(); // 宿主落定：sceneEdited + 广播
}

} // namespace ms
