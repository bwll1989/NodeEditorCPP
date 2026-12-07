// ============================================================================
//  CurveClipSection 实现 —— Curve 曲线编辑区（三维曲线 + 输出消息表）
//
//  交互约定（与 ControlClipSection/MappingClipSection 同源，写回目标为
//  片段域 clip_data）：
//    * 写回 = 800ms 轮询 diff（可见时）——曲线拖拽与消息表编辑都无
//      直写信号（curveChanged 只驱动本区 UI 刷新），diff 快照是唯一
//      真值判据，同时天然防广播回环；
//    * 触发发送 = StatusContainer::instance()->parseOSC（与播放期调度
//      器同一入口）；「测试发送」= 按 fraction=0.5 手动求值一帧；
//    * onlyInternal=true：卡片隐藏 host:port，消息固定走本地状态容器
//     （host/port 不入数据，Control/Mapping 同口径）。
// ============================================================================

#include "CurveClipSection.hpp"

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

#include "CurveViewport.hpp"                     // 同目录：三维曲线视口
#include "FloatDragValueWidget/FloatDragValueWidget.hpp" // GUIElements
#include "OscListWidget/OSCMessageListWidget.hpp"        // OscListWidget 库
#include "Common/Devices/StatusContainer/StatusContainer.h" // parseOSC 发送入口
#include "Common/AppConfig/OSCMessage.h"         // OSCMessage 载荷（parseOSC 入参）
#include "CurvePalette.hpp"

namespace ms {

// ---------------------------------------------------------------------------
// 【2026-11-15 悬垂修复】工作副本片段现查（ControlClipSection 同源）：
// 优先宿主注入的 clip_lookup（按 clip_id 实时定位，vector 搬移安全），
// 无 lookup 兜底工厂时刻指针（旧宿主场景）。
// ---------------------------------------------------------------------------
Clip* CurveClipSection::boundClip() {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

const Clip* CurveClipSection::boundClip() const {
    if (ctx_.clip_lookup) {
        if (Clip* c = ctx_.clip_lookup()) return c;
    }
    return ctx_.clip;
}

// ---------------------------------------------------------------------------
// 构造：控件树 + 预填 + 轮询启动（预填在轮询启动之前——首帧 diff 无变化）
// ---------------------------------------------------------------------------
CurveClipSection::CurveClipSection(const ClipSectionContext& ctx,
                                   QWidget* parent)
    : QWidget(parent), ctx_(ctx) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    // ---- 三维曲线组（对齐节点体系 CurveClipModel::clipPropertyWidget）------
    auto* curve_box = new QGroupBox(tr("三维曲线"), this);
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

    viewport_ = new CurveViewport(curve_box);
    viewport_->setObjectName("curveViewport");
    viewport_->setPath(&path_);
    viewport_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    lay->addWidget(viewport_, 1);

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
    z_edit_ = make_axis(QStringLiteral("Z"));
    point_row->addWidget(point_label_);
    point_row->addWidget(x_edit_, 1);
    point_row->addWidget(y_edit_, 1);
    point_row->addWidget(z_edit_, 1);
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
        tr("播放期间按曲线位置逐帧发送：表达式可用 $x/$y/$z（曲线坐标）、"
           "$percent（片段内进度 0~1）、$frame（片段内相对帧号）；表达式"
           "留空 = 发送列表 [x,y,z]"), msg_box);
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
        path_.addPoint(last + QVector3D(0.5f, 0.5f, 0.0f));
    });
    connect(remove_btn, &QPushButton::clicked, this, [this] {
        path_.removePoint(path_.selectedIndex());
    });
    connect(frame_btn, &QPushButton::clicked, this, [this] {
        if (viewport_) viewport_->frameAll(false);
    });
    connect(closed_box_, &QCheckBox::toggled, &path_, &CurvePath::setClosed);
    connect(x_edit_, &FloatDragValueWidget::valueChanged,
            this, &CurveClipSection::onAxisEdited);
    connect(y_edit_, &FloatDragValueWidget::valueChanged,
            this, &CurveClipSection::onAxisEdited);
    connect(z_edit_, &FloatDragValueWidget::valueChanged,
            this, &CurveClipSection::onAxisEdited);
    connect(&path_, &CurvePath::curveChanged, this,
            [this] { syncEditors(); });
    connect(&path_, &CurvePath::selectionChanged, this,
            [this](int) { syncEditors(); });
    connect(send_btn_, &QPushButton::clicked,
            this, &CurveClipSection::onSendTest);

    syncEditors();
    const QVector3D start_pos = path_.positionAtFraction(0.0);
    readout_->setText(tr("输出 [%1, %2, %3]")
                          .arg(double(start_pos.x()), 0, 'f', 3)
                          .arg(double(start_pos.y()), 0, 'f', 3)
                          .arg(double(start_pos.z()), 0, 'f', 3));

    // ---- 轮询 diff 写回（仅可见时；800ms 对编辑落定足够即时）-----------------
    poll_ = new QTimer(this);
    poll_->setInterval(800);
    connect(poll_, &QTimer::timeout, this, &CurveClipSection::onEdited);
}

CurveClipSection::~CurveClipSection() {
    if (viewport_) {
        viewport_->setPath(nullptr);
        viewport_->releaseResources();
        viewport_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// 可见性驱动轮询：面板显示启动（切到本页/选中即编辑态），隐藏即停——
// 轮询只为「编辑落定」服务，不可见时无编辑可言。
// ---------------------------------------------------------------------------
void CurveClipSection::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (poll_) poll_->start();
}

void CurveClipSection::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (poll_) poll_->stop();
    onEdited(); // 隐藏前把未落定的编辑冲掉（页签切走的瞬间兜底）
}

// ---------------------------------------------------------------------------
// 【ClipSectionInterface】宿主广播灌值（模型→面板向）
// ---------------------------------------------------------------------------
void CurveClipSection::refreshFromClip(const ms::Clip* clip) {
    if (!clip) return; // 签名已类型化（P3-B），无需 static_cast 还原
    refreshFrom(clip->clip_data);
}

// ---------------------------------------------------------------------------
// 「测试发送」：先 diff 落定（确保 clip 与场景副本拿到最新数据），再按
// fraction=0.5 求值一帧——与播放期的发送入口完全一致
//（StatusContainer::parseOSC → 广播链）。
// ---------------------------------------------------------------------------
void CurveClipSection::onSendTest() {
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
// 组合状态 → 紧凑 JSON（{"points","closed","messages"}；messages 直接
// 复用列表 save() 的 "messages" 键）
// ---------------------------------------------------------------------------
QString CurveClipSection::currentJson() const {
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
void CurveClipSection::refreshFrom(const std::string& json) {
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
    if (viewport_) viewport_->frameAll(true);
    syncEditors();
}

// ---------------------------------------------------------------------------
// 轮询落点：组合 JSON ≠ 快照 → 直写片段域 + on_edited 落定
// ---------------------------------------------------------------------------
void CurveClipSection::onEdited() {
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
void CurveClipSection::syncEditors() {
    if (!x_edit_ || !y_edit_ || !z_edit_) return;
    const int index = path_.selectedIndex();
    const bool enabled = index >= 0 && index < path_.points().size();
    x_edit_->setEnabled(enabled);
    y_edit_->setEnabled(enabled);
    z_edit_->setEnabled(enabled);
    if (point_label_) {
        point_label_->setText(enabled ? tr("点 %1").arg(index + 1)
                                      : tr("未选择"));
    }
    if (!enabled) return;
    const QVector3D point = path_.points().at(index);
    const QSignalBlocker block_x(x_edit_);
    const QSignalBlocker block_y(y_edit_);
    const QSignalBlocker block_z(z_edit_);
    x_edit_->setValue(point.x());
    y_edit_->setValue(point.y());
    z_edit_->setValue(point.z());
}

void CurveClipSection::onAxisEdited() {
    const int index = path_.selectedIndex();
    if (index < 0 || index >= path_.points().size()) return;
    path_.setPoint(index, QVector3D(float(x_edit_->value()),
                                    float(y_edit_->value()),
                                    float(z_edit_->value())));
}

// ---------------------------------------------------------------------------
// 消息求值发送（测试发送路径）：逐条按当前曲线位置取值——
//   * 表达式留空 → List [x,y,z]（节点体系 publishAt 同语义）
//   * "[..." 开头 → with(Math) 列表求值（$x/$y/$z/$percent/$frame 注入）
//   * Int/Float → 求值取整/取实；String → 原文直发
// 与 SendScheduler 播放链同构（发送入口同为 parseOSC）。
// ---------------------------------------------------------------------------
void CurveClipSection::sendMessagesAtFraction(double fraction) {
    const QVector3D position = path_.positionAtFraction(fraction);

    QJSEngine engine;
    engine.globalObject().setProperty(QStringLiteral("$percent"), fraction);
    engine.globalObject().setProperty(QStringLiteral("$frame"), 0);
    engine.globalObject().setProperty(QStringLiteral("$x"), double(position.x()));
    engine.globalObject().setProperty(QStringLiteral("$y"), double(position.y()));
    engine.globalObject().setProperty(QStringLiteral("$z"), double(position.z()));

    QVariantList xyz;
    xyz << double(position.x()) << double(position.y()) << double(position.z());

    const int count = list_ ? list_->count() : 0;
    for (int i = 0; i < count; ++i) {
        OSCMessageItemWidget* widget = list_->item(i);
        if (!widget || widget->getAddress().trimmed().isEmpty()) continue;
        OSCMessage message = widget->getMessage();
        const QString expression = widget->getExpression().trimmed();
        if (expression.isEmpty()) {
            message.type = QStringLiteral("List");
            message.value = xyz;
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

    readout_->setText(tr("输出 [%1, %2, %3]")
                          .arg(double(position.x()), 0, 'f', 3)
                          .arg(double(position.y()), 0, 'f', 3)
                          .arg(double(position.z()), 0, 'f', 3));
}

// ---------------------------------------------------------------------------
// 播放头回显（宿主 33ms tick / 拖播放头事件连发经 panel_refs_ 按名调用）：
// 播放头 ∈ [start, start+duration] → viewport 播放弧段/位置点（
// setPlaybackFraction 内部 diff + update）+ readout 输出值。纯显示——
// 不写回、不发消息（发送链在 SendScheduler 播放快照，与此无涉）。
// 区间外不更新（保留最后位置——播放头离开后曲线停在末次状态）。
// 【CPU 治理（2026-12-07）】三闸：
//   1) 25ms 节流：拖播放头事件连发（数百 Hz）直驱 QOpenGLWidget 全量
//      GL 重绘 = CPU 飙升——窗口内只记 pending，闸后单发补尾帧（最终
//      位置必达）；播放期 33ms tick 间隔 > 25ms 天然全通过；
//   2) fraction 短路：与上次已回显值差 <1e-6 → 整段跳过（连 readout
//      setText 都不发——同文本 QLabel 也会触发重排）；
//   3) 上游 isVisible 过滤（适配器侧）：面板不可见不 invoke。
// ---------------------------------------------------------------------------
void CurveClipSection::refreshPlayhead(qint64 now_us) {
    if (!viewport_ || now_us < 0) return;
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

    viewport_->setPlaybackFraction(fraction);

    if (readout_) {
        const QVector3D position = path_.positionAtFraction(fraction);
        readout_->setText(tr("输出 [%1, %2, %3]")
                              .arg(double(position.x()), 0, 'f', 3)
                              .arg(double(position.y()), 0, 'f', 3)
                              .arg(double(position.z()), 0, 'f', 3));
    }
}

} // namespace ms
