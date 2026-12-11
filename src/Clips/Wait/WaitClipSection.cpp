// ============================================================================
//  WaitClipSection 实现 —— Wait 片段等待说明区
//
//  交互约定（与 TriggerClipSection 同源，写回目标为片段域 clip_data）：
//    * 写回 = 800ms 轮询 diff（可见时）；空串 = 默认（不限时）；解析失败
//      = 保现值 + qWarning + 不动快照（三态范式）。
//  【2026-12-08 用户定案】"最长保持"属性删除——面板只剩语义说明；
//  serialize 恒写 timeoutUs=0（不限），执行链 gate_timeout 兼容保留。
// ============================================================================

#include "WaitClipSection.hpp"

#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>

namespace ms {

Clip* WaitClipSection::boundClip() {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

const Clip* WaitClipSection::boundClip() const {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

WaitClipSection::WaitClipSection(const ClipSectionContext& ctx,
                                 QWidget* parent)
    : QWidget(parent), ctx_(ctx) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto* box = new QGroupBox(tr("等待"), this);
    auto* lay = new QVBoxLayout(box);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    hint_ = new QLabel(
        tr("播放头到达本点暂停，按空格 / 播放键继续播放（等待即暂停，"
           "无独立放行键）"), box);
    hint_->setObjectName("waitHint");
    hint_->setStyleSheet(QStringLiteral("color:#888;"));
    hint_->setWordWrap(true);
    lay->addWidget(hint_);

    root->addWidget(box);

    // ---- 预填（片段域 clip_data → 表单）--------------------------------------
    if (const Clip* c = boundClip()) applyJson(QString::fromStdString(c->clip_data));

    // ---- 轮询 diff 写回（仅可见时）--------------------------------------------
    poll_ = new QTimer(this);
    poll_->setInterval(800);
    connect(poll_, &QTimer::timeout, this, &WaitClipSection::onEdited);
}

void WaitClipSection::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (poll_) poll_->start();
}

void WaitClipSection::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (poll_) poll_->stop();
    onEdited(); // 隐藏前把未落定的编辑冲掉
}

void WaitClipSection::refreshFromClip(const ms::Clip* clip) {
    if (!clip) return;
    applyJson(QString::fromStdString(clip->clip_data));
}

QString WaitClipSection::serialize() const {
    QJsonObject o;
    // 【2026-12-08 用户定案】"最长保持"属性删除：恒写 0（不限）——旧存档
    // 打开面板后即被归零；执行链（controller gate_timeout）兼容保留，
    // timeoutUs=0 不启动超时。等待只靠空格/播放键放行。
    o["timeoutUs"] = 0.0;
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void WaitClipSection::applyJson(const QString& q) {
    if (q.isEmpty()) { // 空串 = 默认（不限时）
        last_json_.clear();
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(q.toUtf8());
    if (!doc.isObject()) { // 非空但解析失败：保现值 + 留证 + 不动快照
        qWarning("wait: clip_data parse failed, keeping current values: %s",
                 q.left(120).toUtf8().constData());
        return;
    }
    // 无控件可灌（属性已删除）——仅维护 diff 快照
    last_json_ = q; // 成功才更新快照（赋值必须在解析验证之后——三态铁律）
}

void WaitClipSection::onEdited() {
    Clip* c = boundClip();
    if (!c) return;
    const QString now = serialize();
    if (now == last_json_) return; // 无变化
    c->clip_data = now.toStdString();
    last_json_ = now;
    if (ctx_.on_edited) ctx_.on_edited(); // 宿主落定：sceneEdited + 广播
}

} // namespace ms
