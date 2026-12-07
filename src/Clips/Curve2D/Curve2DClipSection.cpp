// ============================================================================
//  Curve2DClipSection 实现 —— Curve2D 二维曲线编辑区（XY 正交 + 输出消息表）
//
//  派生自 Curve3D 的 CurveClipSection（结构副本，2026-12-07 三维分化）：
//  差异 = 视口换 Curve2DEditor（QPainter 正交，非 GL）、轴编辑去 Z、
//  输出投影 [x,y]、注入变量 $x/$y。写回/回显/防回环约定同源——改动两区
//  须同步。
// ============================================================================

#include "Curve2DClipSection.hpp"

#include <QCheckBox>
#include <QElapsedTimer>                         // 播放头回显 25ms 节流闸
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPoint>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath> // std::abs（fraction 短路）

#include "Curve2DEditor.hpp"                     // 同目录：二维正交编辑器
#include "FloatDragValueWidget/FloatDragValueWidget.hpp" // GUIElements
#include "OscListWidget/OSCMessageListWidget.hpp"        // OscListWidget 库
#include "Common/Devices/StatusContainer/StatusContainer.h" // parseOSC 发送入口
#include "Common/AppConfig/OSCMessage.h"         // OSCMessage 载荷（parseOSC 入参）

namespace ms {

// ---------------------------------------------------------------------------
// 【2026-11-15 悬垂修复】工作副本片段现查（Curve3D 同源）
// ---------------------------------------------------------------------------
Clip* Curve2DClipSection::boundClip() {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

const Clip* Curve2DClipSection::boundClip() const {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

// ---------------------------------------------------------------------------
// 构造：控件树 + 预填 + 轮询启动（预填在轮询启动之前——首帧 diff 无变化）
// ---------------------------------------------------------------------------
Curve2DClipSection::Curve2DClipSection(const ClipSectionContext& ctx,
                                       QWidget* parent)
    : QWidget(parent), ctx_(ctx) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    // ---- 二维曲线组（对齐节点体系 Curve2D 编辑器）--------------------------
    auto* curve_box = new QGroupBox(tr("二维曲线（XY 平面）"), this);
    auto* lay = new QVBoxLayout(curve_box);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    auto* tools = new QHBoxLayout();
    auto* add_btn = new QPushButton(tr("添加点"), curve_box);
    auto* remove_btn = new QPushButton(tr("删除点"), curve_box);
    auto* frame_btn = new QPushButton(tr("适应视图"), curve_box);
    closed_box_ = new QCheckBox(tr("闭合"), curve_box);
    closed_box_->setObjectName("curveClosed");
    tools->addWidget(add_btn);
    tools->addWidget(remove_btn);
    tools->addWidget(frame_btn);
    tools->addWidget(closed_box_);
    tools->addStretch();
    lay->addLayout(tools);

    editor_ = new Curve2DEditor(curve_box);
    editor_->setObjectName("curveEditor");
    editor_->setPath(&path_);
    editor_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    lay->addWidget(editor_, 1);

    auto* point_row = new QHBoxLayout();
    point_label_ = new QLabel(curve_box);
    auto make_axis = [this](const QString& suffix) {
        auto* editor = new FloatDragValueWidget(this);
        editor->setRange(-10000.0, 10000.0);
        editor->setDecimals(3);
        editor->setSingleStep(0.01);
        editor->setSuffix(suffix);
        return editor;
    };
    x_edit_ = make_axis(QStringLiteral("X"));
    y_edit_ = make_axis(QStringLiteral("Y"));
    point_row->addWidget(point_label_);
    point_row->addWidget(x_edit_, 1);
    point_row->addWidget(y_edit_, 1);
    lay->addLayout(point_row);

    readout_ = new QLabel(curve_box);
    readout_->setObjectName("curveReadout");
    readout_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(readout_);

    root->addWidget(curve_box);

    // ---- 输出消息组（播放期逐帧求值发送）------------------------------------
    auto* msg_box = new QGroupBox(tr("输出消息"), this);
    auto* mlay = new QVBoxLayout(msg_box);
    mlay->setContentsMargins(6, 6, 6, 6);
    mlay->setSpacing(4);

    auto* hint = new QLabel(
        tr("播放期间按曲线位置逐帧发送：表达式可用 $x/$y（曲线坐标）、"
           "$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式"
           "留空 = 发送列表 [x,y]"), msg_box);
    hint->setObjectName("curveHint");
    hint->setStyleSheet(QStringLiteral("color:#888;"));
    hint->setWordWrap(true);
    mlay->addWidget(hint);

    list_ = new OSCMessageListWidget(/*onlyInternal=*/true, msg_box);
    list_->setObjectName("curveMessages");
    list_->setMinimumHeight(96);
    mlay->addWidget(list_);

    auto* btn_row = new QHBoxLayout();
    btn_row->addStretch(1);
    send_btn_ = new QPushButton(tr("测试发送"), msg_box);
    send_btn_->setObjectName("curveSend");
    send_btn_->setToolTip(tr("按曲线中点（50% 进度）求值一次并全部发送"
                             "（与播放触发同一入口）"));
    btn_row->addWidget(send_btn_);
    mlay->addLayout(btn_row);

    root->addWidget(msg_box);

    // ---- 预填（片段域 clip_data → 曲线 + 消息表）----------------------------
    if (const Clip* c = boundClip()) refreshFrom(c->clip_data);

    // ---- 信号连接 ------------------------------------------------------------
    connect(add_btn, &QPushButton::clicked, this, [this] {
        const QVector3D last = path_.points().isEmpty()
                                   ? QVector3D()
                                   : path_.points().last();
        path_.addPoint(last + QVector3D(0.5f, 0.5f, 0.0f)); // z 恒 0（2D 语义）
    });
    connect(remove_btn, &QPushButton::clicked, this, [this] {
        path_.removePoint(path_.selectedIndex());
    });
    connect(frame_btn, &QPushButton::clicked, this, [this] {
        if (editor_) editor_->frameAll();
    });
    connect(closed_box_, &QCheckBox::toggled, &path_, &CurvePath::setClosed);
    connect(x_edit_, &FloatDragValueWidget::valueChanged,
            this, &Curve2DClipSection::onAxisEdited);
    connect(y_edit_, &FloatDragValueWidget::valueChanged,
            this, &Curve2DClipSection::onAxisEdited);
    connect(&path_, &CurvePath::curveChanged, this,
            [this] { syncEditors(); });
    connect(&path_, &CurvePath::selectionChanged, this,
            [this](int) { syncEditors(); });
    connect(send_btn_, &QPushButton::clicked,
            this, &Curve2DClipSection::onSendTest);

    syncEditors();
    const QVector3D start_pos = path_.positionAtFraction(0.0);
    readout_->setText(tr("输出 [%1, %2]")
                          .arg(double(start_pos.x()), 0, 'f', 3)
                          .arg(double(start_pos.y()), 0, 'f', 3));

    // ---- 轮询 diff 写回（仅可见时；800ms 对编辑落定足够即时）-----------------
    poll_ = new QTimer(this);
    poll_->setInterval(800);
    connect(poll_, &QTimer::timeout, this, &Curve2DClipSection::onEdited);
}

Curve2DClipSection::~Curve2DClipSection() {
    if (editor_) {
        editor_->setPath(nullptr); // 摘曲线防销毁序竞态（QPainter 视口，无 GL 资源）
        editor_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// 可见性驱动轮询（同 Curve3D）
// ---------------------------------------------------------------------------
void Curve2DClipSection::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (poll_) poll_->start();
}

void Curve2DClipSection::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (poll_) poll_->stop();
    onEdited(); // 隐藏前把未落定的编辑冲掉（页签切走的瞬间兜底）
}

// ---------------------------------------------------------------------------
// 【ClipSectionInterface】宿主广播灌值（模型→面板向）
// ---------------------------------------------------------------------------
void Curve2DClipSection::refreshFromClip(const ms::Clip* clip) {
    if (!clip) return; // 签名已类型化（P3-B），无需 static_cast 还原
    refreshFrom(clip->clip_data);
}

// ---------------------------------------------------------------------------
// 「测试发送」（Curve3D 同源）
// ---------------------------------------------------------------------------
void Curve2DClipSection::onSendTest() {
    Clip* c = boundClip();
    if (!c) return;
    const QString now = currentJson();
    if (now != last_json_) { // 编辑未落定：先写回（不经 on_edited 二次 diff）
        c->clip_data = now.toStdString();
        last_json_ = now;
        if (ctx_.on_edited) ctx_.on_edited();
    }
    sendMessagesAtFraction(0.5);
}

// ---------------------------------------------------------------------------
// 组合状态 → 紧凑 JSON（{"points","closed","messages"}）
// ---------------------------------------------------------------------------
QString Curve2DClipSection::currentJson() const {
    QJsonObject obj;
    obj[QStringLiteral("points")] = path_.toJson();
    obj[QStringLiteral("closed")] = path_.isClosed();
    if (list_) obj[QStringLiteral("messages")] =
        list_->save()[QStringLiteral("messages")].toArray();
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

// ---------------------------------------------------------------------------
// clip_data → 曲线 + 消息表灌值（空串/解析失败 = 默认曲线 + 清空列表；
// diff 快照更新）
// ---------------------------------------------------------------------------
void Curve2DClipSection::refreshFrom(const std::string& json) {
    const QString q = QString::fromStdString(json);
    if (q == last_json_) return; // 内容未变：不重灌（防回环 + 保编辑焦点）
    last_json_ = q;

    const QJsonDocument doc = QJsonDocument::fromJson(q.toUtf8());
    const QJsonObject obj = doc.isObject() ? doc.object() : QJsonObject();
    {
        const QSignalBlocker block_path(&path_); // 防灌值信号回环（防御性）
        path_.fromJson(obj[QStringLiteral("points")].toArray(),
                       obj[QStringLiteral("closed")].toBool(false));
    }
    if (list_) {
        const QSignalBlocker block_list(list_); // 列表无对外信号，防御性包裹
        list_->load(obj);
    }
    if (closed_box_) {
        const QSignalBlocker block_box(closed_box_);
        closed_box_->setChecked(path_.isClosed());
    }
    if (editor_) editor_->frameAll();
    syncEditors();
}

// ---------------------------------------------------------------------------
// 轮询落点（Curve3D 同源）
// ---------------------------------------------------------------------------
void Curve2DClipSection::onEdited() {
    Clip* c = boundClip();
    if (!c) return;
    const QString now = currentJson();
    if (now == last_json_) return; // 无变化
    c->clip_data = now.toStdString();
    last_json_ = now;
    if (ctx_.on_edited) ctx_.on_edited(); // 宿主落定：sceneEdited + 广播
}

// ---------------------------------------------------------------------------
// 轴编辑器/选中点 UI 同步（曲线编辑与点选切换共用）
// ---------------------------------------------------------------------------
void Curve2DClipSection::syncEditors() {
    if (!x_edit_ || !y_edit_) return;
    const int index = path_.selectedIndex();
    const bool enabled = index >= 0 && index < path_.points().size();
    x_edit_->setEnabled(enabled);
    y_edit_->setEnabled(enabled);
    if (point_label_) {
        point_label_->setText(enabled ? tr("点 %1").arg(index + 1)
                                      : tr("未选择"));
    }
    if (!enabled) return;
    const QVector3D point = path_.points().at(index);
    const QSignalBlocker block_x(x_edit_);
    const QSignalBlocker block_y(y_edit_);
    x_edit_->setValue(point.x());
    y_edit_->setValue(point.y());
}

void Curve2DClipSection::onAxisEdited() {
    const int index = path_.selectedIndex();
    if (index < 0 || index >= path_.points().size()) return;
    const QVector3D point = path_.points().at(index);
    path_.setPoint(index, QVector3D(float(x_edit_->value()),
                                    float(y_edit_->value()),
                                    0.0f)); // z 恒 0（2D 语义）
}

// ---------------------------------------------------------------------------
// 消息求值发送（测试发送路径）：逐条按当前曲线位置取值——
//   * 表达式留空 → List [x,y]（2D 投影）
//   * "[..." 开头 → with(Math) 列表求值（$x/$y/$percent/$frame 注入）
//   * Int/Float → 求值取整/取实；String → 原文直发
// 与 SendScheduler 播放链同构（发送入口同为 parseOSC）。
// ---------------------------------------------------------------------------
void Curve2DClipSection::sendMessagesAtFraction(double fraction) {
    const QVector3D position = path_.positionAtFraction(fraction);

    QJSEngine engine;
    engine.globalObject().setProperty(QStringLiteral("$percent"), fraction);
    engine.globalObject().setProperty(QStringLiteral("$frame"), 0);
    engine.globalObject().setProperty(QStringLiteral("$x"), double(position.x()));
    engine.globalObject().setProperty(QStringLiteral("$y"), double(position.y()));

    QVariantList xy;
    xy << double(position.x()) << double(position.y());

    const int count = list_ ? list_->count() : 0;
    for (int i = 0; i < count; ++i) {
        OSCMessageItemWidget* widget = list_->item(i);
        if (!widget || widget->getAddress().trimmed().isEmpty()) continue;
        OSCMessage message = widget->getMessage();
        const QString expression = widget->getExpression().trimmed();
        if (expression.isEmpty()) {
            message.type = QStringLiteral("List");
            message.value = xy;
        } else if (expression.startsWith(QLatin1Char('['))) {
            message.type = QStringLiteral("List");
            const QJSValue result = engine.evaluate(
                QStringLiteral("with(Math) { (%1) }").arg(expression));
            QVariantList list;
            if (!result.isError() && result.isArray()) {
                const int n = result.property(QStringLiteral("length")).toInt();
                list.reserve(n);
                for (int k = 0; k < n; ++k) {
                    const QJSValue el = result.property(k);
                    if (el.isNumber())      list.append(el.toNumber());
                    else if (el.isBool())   list.append(el.toBool());
                    else                    list.append(el.toString());
                }
            } else {
                const QJsonDocument doc =
                    QJsonDocument::fromJson(expression.toUtf8());
                if (doc.isArray()) list = doc.array().toVariantList();
            }
            message.value = list;
        } else if (message.type == QLatin1String("Int")) {
            const QJSValue r = engine.evaluate(
                QStringLiteral("with(Math) { %1 }").arg(expression));
            message.value = r.isError() ? 0 : r.toInt();
        } else if (message.type == QLatin1String("Float")) {
            const QJSValue r = engine.evaluate(
                QStringLiteral("with(Math) { %1 }").arg(expression));
            message.value = r.isError() ? 0.0 : r.toNumber();
        } else {
            message.type = QStringLiteral("String");
            message.value = expression;
        }
        StatusContainer::instance()->parseOSC(message);
    }

    readout_->setText(tr("输出 [%1, %2]")
                          .arg(double(position.x()), 0, 'f', 3)
                          .arg(double(position.y()), 0, 'f', 3));
}

// ---------------------------------------------------------------------------
// 播放头回显（宿主 33ms tick / 拖播放头事件连发经 panel_refs_ 按名调用）：
// 播放头 ∈ [start, start+duration] → 编辑器播放头 + readout 输出值。纯
// 显示——不写回、不发消息。区间外不更新（保留末次显示）。
// 【CPU 治理】三闸同 Curve3D（25ms 节流 + fraction 短路 + 上游过滤）。
// ---------------------------------------------------------------------------
void Curve2DClipSection::refreshPlayhead(qint64 now_us) {
    if (!editor_ || now_us < 0) return;
    const Clip* c = boundClip();
    if (!c) return; // 片段已删：显示冻结（同宿主广播既有语义）
    const qint64 st = c->start_us;
    const qint64 du = qint64(c->duration_us);
    if (du <= 0) return;
    if (now_us < st || now_us > st + du) return; // 区间外：保留末次显示

    // ---- 25ms 节流闸（懒建计时器；窗口内记 pending 等闸后补尾帧）--------
    if (!echo_gate_) {
        echo_gate_ = new QElapsedTimer();
        echo_gate_->start();
    }
    if (echo_gate_->elapsed() < 25) {
        pending_echo_us_ = now_us;
        if (!echo_timer_) {
            echo_timer_ = new QTimer(this);
            echo_timer_->setSingleShot(true);
            connect(echo_timer_, &QTimer::timeout, this, [this] {
                if (pending_echo_us_ >= 0) {
                    const qint64 us = pending_echo_us_;
                    pending_echo_us_ = -1;
                    refreshPlayhead(us); // 补尾帧（此刻 elapsed ≥ 25ms，直通）
                }
            });
        }
        if (!echo_timer_->isActive())
            echo_timer_->start(25 - int(echo_gate_->elapsed()) + 1);
        return;
    }
    echo_gate_->restart();
    pending_echo_us_ = -1;

    const double fraction = double(now_us - st) / double(du);
    if (std::abs(fraction - last_echo_fraction_) < 1.0e-6) return; // 静止短路
    last_echo_fraction_ = fraction;

    editor_->setPlaybackFraction(fraction);

    if (readout_) {
        const QVector3D position = path_.positionAtFraction(fraction);
        readout_->setText(tr("输出 [%1, %2]")
                              .arg(double(position.x()), 0, 'f', 3)
                              .arg(double(position.y()), 0, 'f', 3));
    }
}

} // namespace ms
