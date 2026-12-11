// ============================================================================
//  JumpClipSection 实现 —— Jump 片段跳转目标区
//
//  交互约定（与 TriggerClipSection 同源，写回目标为片段域 clip_data）：
//    * 写回 = 800ms 轮询 diff（可见时）；三态解析范式（空串=默认/解析
//      失败=保现值+qWarning/成功才动快照）。
// ============================================================================

#include "JumpClipSection.hpp"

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

namespace ms {

Clip* JumpClipSection::boundClip() {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

const Clip* JumpClipSection::boundClip() const {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

JumpClipSection::JumpClipSection(const ClipSectionContext& ctx,
                                 QWidget* parent)
    : QWidget(parent), ctx_(ctx) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto* box = new QGroupBox(tr("跳转"), this);
    auto* lay = new QVBoxLayout(box);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    hint_ = new QLabel(
        tr("播放头到达本点不停留，直接跳转到所选标记/起点"
           "（标尺右键可打标记；可做循环/跳段结构）"), box);
    hint_->setObjectName("jumpHint");
    hint_->setStyleSheet(QStringLiteral("color:#888;"));
    hint_->setWordWrap(true);
    lay->addWidget(hint_);

    // ---- 标记点选择（2026-12-07）：下拉列宿主标尺书签（ms::Timeline.
    // markers，经 ctx.marker_lookup 现取）。【用户定案】目标时刻只读显示
    //——用户只操作下拉，不手填时间；默认项 = 回到起点（targetUs=0）。
    // 【2026-12-08 活引用】targetName=引用键：marker 拖拽移位后，面板显示
    //（refreshMarkerCombo 同步）与跳转执行（adapter 按名现查）均跟随现值；
    // clip_data.targetUs 快照降级为回退值（marker 删除/改名时兜底）。
    auto* combo_row = new QHBoxLayout();
    combo_row->addWidget(new QLabel(tr("跳转目标"), box));
    marker_combo_ = new QComboBox(box);
    marker_combo_->setObjectName("jumpMarker");
    marker_combo_->addItem(QStringLiteral("Back to Start"), QVariant(static_cast<qlonglong>(0)));
    combo_row->addWidget(marker_combo_, 1);
    lay->addLayout(combo_row);
    connect(marker_combo_, &QComboBox::activated, this, [this](int idx) {
        if (idx < 0) return;
        const QVariant usVar = marker_combo_->itemData(idx);
        const qint64 us = usVar.isValid() ? usVar.toLongLong() : 0;
        if (target_us_) { const QSignalBlocker b(target_us_); target_us_->setValue(us / 1e6); }
        target_name_ = (idx == 0) ? QString() : marker_combo_->itemText(idx);
        onEdited(); // 快照写盘（targetUs/targetName 已随所选落定）
    });

    // 目标时刻（只读显示——随下拉联动，用户不可手改）
    auto* target_row = new QHBoxLayout();
    target_row->addWidget(new QLabel(tr("目标时刻"), box));
    target_us_ = new QDoubleSpinBox(box);
    target_us_->setObjectName("jumpTarget");
    target_us_->setRange(0.0, 36000.0);
    target_us_->setDecimals(3);
    target_us_->setReadOnly(true); // 时间只是显示（用户定案：操作归下拉）
    target_us_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    target_us_->setSuffix(tr(" 秒"));
    target_us_->setToolTip(tr("由所选标记决定（只读显示）"));
    target_row->addWidget(target_us_, 1);
    lay->addLayout(target_row);
    // 【2026-12-08 用户定案】"目标标记名"控件删除——名字无编辑/阅读价值，
    // 仅作内部引用键（下拉选中恢复 + 写盘快照），见 hpp target_name_。

    root->addWidget(box);

    // ---- 预填（片段域 clip_data → 表单）--------------------------------------
    if (const Clip* c = boundClip()) applyJson(QString::fromStdString(c->clip_data));

    // ---- 轮询 diff 写回（仅可见时）--------------------------------------------
    poll_ = new QTimer(this);
    poll_->setInterval(800);
    // 每拍顺带重灌标记下拉（宿主侧可随时打点/删点；表小零开销）
    connect(poll_, &QTimer::timeout, this, [this] {
        refreshMarkerCombo();
        onEdited();
    });
}

void JumpClipSection::refreshMarkerCombo() {
    if (!marker_combo_) return;
    // 现取宿主标记表（无 lookup/宿主未注入 = 空表，仅"回到起点"项）
    std::vector<ms::Marker> markers;
    if (ctx_.marker_lookup) markers = ctx_.marker_lookup();
    // 重建项；当前引用按内部 target_name_ 匹配恢复（快照语义下名 = 引用
    // 键；空名/未匹配 = 回到起点项）
    const QString current = target_name_;
    const QSignalBlocker b(marker_combo_);
    marker_combo_->clear();
    marker_combo_->addItem(QStringLiteral("Back to Start"),
                           QVariant(static_cast<qlonglong>(0)));
    int restore = current.isEmpty() ? 0 : -1;
    int idx = 1;
    for (const auto& m : markers) {
        const QString name = QString::fromStdString(m.name);
        marker_combo_->addItem(
            name, QVariant(static_cast<qlonglong>(m.time_us)));
        if (!current.isEmpty() && name == current) restore = idx;
        ++idx;
    }
    marker_combo_->setCurrentIndex(restore < 0 ? 0 : restore);
    // 【2026-12-08 活引用】当前引用 marker 存在 → 目标时刻显示现值：
    // marker 拖拽移位后面板跟随（用户报告：拖拽后 jump 位置不更新）。
    // clip_data.targetUs 快照降级为回退值（marker 删除/改名时兜底）；
    // 显示差值经 800ms poll onEdited diff 落回 clip_data（幂等一次）。
    if (restore > 0 && target_us_) {
        const QVariant usVar = marker_combo_->itemData(restore);
        if (usVar.isValid()) {
            const QSignalBlocker b(target_us_);
            target_us_->setValue(usVar.toLongLong() / 1e6);
        }
    }
}

void JumpClipSection::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    refreshMarkerCombo(); // 打开即灌最新标记表（期间宿主可能增删过）
    if (poll_) poll_->start();
}

void JumpClipSection::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (poll_) poll_->stop();
    onEdited(); // 隐藏前把未落定的编辑冲掉
}

void JumpClipSection::refreshFromClip(const ms::Clip* clip) {
    if (!clip) return;
    applyJson(QString::fromStdString(clip->clip_data));
}

QString JumpClipSection::serialize() const {
    QJsonObject o;
    // 【2026-12-07 单位修】写盘存 μs（执行链 fireJumpCommand 按 μs seek；
    // 旧版误存秒值——读端按 μs 解析恒≈0 = "跳转恒到起点"根因）
    o["targetUs"] = target_us_ ? target_us_->value() * 1e6 : 0.0;
    o["targetName"] = target_name_;
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void JumpClipSection::applyJson(const QString& q) {
    if (q.isEmpty()) { // 空串 = 默认（回到起点）
        if (target_us_) { const QSignalBlocker b(target_us_); target_us_->setValue(0.0); }
        target_name_.clear();
        last_json_.clear();
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(q.toUtf8());
    if (!doc.isObject()) { // 非空但解析失败：保现值 + 留证 + 不动快照
        qWarning("jump: clip_data parse failed, keeping current values: %s",
                 q.left(120).toUtf8().constData());
        return;
    }
    const QJsonObject o = doc.object();
    if (target_us_) {
        const QSignalBlocker b(target_us_);
        target_us_->setValue(o["targetUs"].toDouble(0.0) / 1e6);
    }
    target_name_ = o["targetName"].toString();
    last_json_ = q; // 成功才更新快照（赋值必须在解析验证之后——三态铁律）
}

void JumpClipSection::onEdited() {
    Clip* c = boundClip();
    if (!c) return;
    const QString now = serialize();
    if (now == last_json_) return; // 无变化
    c->clip_data = now.toStdString();
    last_json_ = now;
    if (ctx_.on_edited) ctx_.on_edited(); // 宿主落定：sceneEdited + 广播
}

} // namespace ms
