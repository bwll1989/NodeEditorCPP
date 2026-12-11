// ============================================================================
//  Curve1DClipSection 实现 —— Curve1D 一维函数包络编辑区（y=f(progress) +
//  输出消息表）
//
//  派生自 Curve2D 的 Curve2DClipSection（结构副本，2026-12-07 三维分化）：
//  差异 = 视口换 Curve1DEditor（函数图，X 轴恒完整周期）、无闭合选项
// （normalizeCurve1D 强制开放）、输出投影单值、注入变量 $value。
//  写回/回显/防回环约定同源——改动三区须同步。
// ============================================================================

#include "Curve1DClipSection.hpp"

#include <QDebug>
#include <QElapsedTimer>                         // 播放头回显 25ms 节流闸
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm> // std::clamp/std::max/std::min（轴编辑邻域钳制）
#include <cmath> // std::abs（fraction 短路）

#include "Curve1DEditor.hpp"                     // 同目录：一维函数图编辑器
#include "Curve1DCore.hpp"                       // curve1DValueAt/normalizeCurve1D
#include "FloatDragValueWidget/FloatDragValueWidget.hpp" // GUIElements
#include "OscListWidget/OSCMessageListWidget.hpp"        // OscListWidget 库
#include "Common/Devices/StatusContainer/StatusContainer.h" // parseOSC 发送入口
#include "Common/AppConfig/OSCMessage.h"         // OSCMessage 载荷（parseOSC 入参）

namespace ms {

// ---------------------------------------------------------------------------
// 【2026-11-15 悬垂修复】工作副本片段现查（Curve2D/3D 同源）：
// lookup 已注入即以现查结果为唯一真值——落空(nullptr)=片段已删，
// 调用方空守卫安全跳过；仅旧宿主（无 lookup）兜底工厂时刻指针。
// 【2026-12-07 审计 ARC-1】旧写法 lookup 落空时穿透到工厂指针，片段删后
// poll/回显路径读写悬垂（堆破坏），与 ClipSectionContext 契约不符。
// ---------------------------------------------------------------------------
Clip* Curve1DClipSection::boundClip() {
    return ctx_.clip_lookup ? ctx_.clip_lookup() : ctx_.clip;
}

const Clip* Curve1DClipSection::boundClip() const {
    return ctx_.clip_lookup ? ctx_.clip_lookup() : ctx_.clip;
}

// ---------------------------------------------------------------------------
// 构造：控件树 + 预填 + 轮询启动（预填在轮询启动之前——首帧 diff 无变化）
// ---------------------------------------------------------------------------
Curve1DClipSection::Curve1DClipSection(const ClipSectionContext& ctx,
                                       QWidget* parent)
    : QWidget(parent), ctx_(ctx) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    // ---- 一维函数曲线组（对齐节点体系 Curve1D 编辑器）----------------------
    auto* curve_box = new QGroupBox(tr("一维曲线（y = f(progress)）"), this);
    auto* lay = new QVBoxLayout(curve_box);
    lay->setContentsMargins(6, 6, 6, 6);
    lay->setSpacing(4);

    auto* tools = new QHBoxLayout();
    auto* add_btn = new QPushButton(tr("添加点"), curve_box);
    auto* remove_btn = new QPushButton(tr("删除点"), curve_box);
    auto* fit_btn = new QPushButton(tr("适应视图"), curve_box);
    tools->addWidget(add_btn);
    tools->addWidget(remove_btn);
    tools->addWidget(fit_btn);
    tools->addStretch();
    lay->addLayout(tools);

    editor_ = new Curve1DEditor(curve_box);
    editor_->setObjectName("curveEditor");
    editor_->setPaths({&path_}); // setPaths 自动选中首条（审计 STD-10，无需 setActiveIndex）
    editor_->setPercentX(true); // X 轴刻度 0~100（百分比进度，对齐 2D/3D 数值轴风格）
    editor_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    lay->addWidget(editor_, 1);

    auto* point_row = new QHBoxLayout();
    // X = 进度 0~100（显示层百分比；数据层 0~1，读写 ×100/÷100 换算）
    x_edit_ = new FloatDragValueWidget(this);
    x_edit_->setRange(0.0, 100.0);
    x_edit_->setDecimals(1);
    x_edit_->setSingleStep(1.0);
    x_edit_->setSuffix(QStringLiteral("X"));
    y_edit_ = new FloatDragValueWidget(this);
    y_edit_->setRange(-1.0e9, 1.0e9); // 值无实际限制（有限大范围保进度条着色正常）
    y_edit_->setDecimals(3);
    y_edit_->setSingleStep(0.01);
    y_edit_->setSuffix(QStringLiteral("Y"));
    point_row->addWidget(x_edit_, 1);
    point_row->addWidget(y_edit_, 1);
    lay->addLayout(point_row);

    root->addWidget(curve_box);

    // ---- 输出消息组（播放期逐帧求值发送）------------------------------------
    auto* msg_box = new QGroupBox(tr("输出消息"), this);
    auto* mlay = new QVBoxLayout(msg_box);
    mlay->setContentsMargins(6, 6, 6, 6);
    mlay->setSpacing(4);

    auto* hint = new QLabel(tr("播放期间按包络取值逐帧发送"), msg_box);
    hint->setObjectName("curveHint");
    hint->setStyleSheet(QStringLiteral("color:#888;"));
    mlay->addWidget(hint);

    list_ = new OSCMessageListWidget(/*onlyInternal=*/true, msg_box);
    list_->setObjectName("curveMessages");
    list_->setMinimumHeight(96);
    mlay->addWidget(list_);

    auto* btn_row = new QHBoxLayout();
    btn_row->addStretch(1);
    send_btn_ = new QPushButton(QStringLiteral("Test Send"), msg_box);
    send_btn_->setObjectName("curveSend");
    send_btn_->setToolTip(tr("按包络中点（50% 进度）求值一次并全部发送"
                             "（与播放触发同一入口）\n"
                             "表达式可用 $value（曲线输出值）、$percent"
                             "（片段内进度 0~1）、$frame（片段内相对帧号）；"
                             "表达式留空 = 发送单值列表 [value]"));
    btn_row->addWidget(send_btn_);
    mlay->addLayout(btn_row);

    root->addWidget(msg_box);

    // ---- 预填（片段域 clip_data → 曲线 + 消息表）----------------------------
    if (const Clip* c = boundClip()) refreshFrom(c->clip_data);

    // ---- 信号连接 ------------------------------------------------------------
    connect(add_btn, &QPushButton::clicked, this, [this] {
        // X 沿进度推进 0.05（normalizeCurve1D 钳制 0~1；Y 沿用末点值）
        const QVector3D last = path_.points().isEmpty()
                                   ? QVector3D(0.0f, 0.0f, 0.0f)
                                   : path_.points().last();
        path_.addPoint(last + QVector3D(0.05f, 0.0f, 0.0f));
        normalizeCurve1D(&path_); // X 升序 + 钳 0~1（函数语义）
    });
    connect(remove_btn, &QPushButton::clicked, this, [this] {
        path_.removePoint(path_.selectedIndex());
    });
    connect(fit_btn, &QPushButton::clicked, this, [this] {
        if (editor_) editor_->fitY(); // Y 轴适配值域（X 轴恒完整周期）
    });
    connect(x_edit_, &FloatDragValueWidget::valueChanged,
            this, &Curve1DClipSection::onAxisEdited);
    connect(y_edit_, &FloatDragValueWidget::valueChanged,
            this, &Curve1DClipSection::onAxisEdited);
    connect(&path_, &CurvePath::curveChanged, this,
            [this] { syncEditors(); });
    connect(&path_, &CurvePath::selectionChanged, this,
            [this](int) { syncEditors(); });
    connect(send_btn_, &QPushButton::clicked,
            this, &Curve1DClipSection::onSendTest);

    syncEditors();

    // ---- 轮询 diff 写回（仅可见时；800ms 对编辑落定足够即时）-----------------
    poll_ = new QTimer(this);
    poll_->setInterval(800);
    connect(poll_, &QTimer::timeout, this, &Curve1DClipSection::onEdited);
}

Curve1DClipSection::~Curve1DClipSection() {
    // 【2026-12-07 审计 ARC-3】销毁前冲刷未落定编辑：Qt 在 ~QWidget 基类期
    // 派发 Hide 时 vtable 已收窄，派生类 hideEvent 不可达——「拖完立刻关面板」
    // 序列的最后 800ms 编辑在此兜底。onEdited 自带 boundClip 空守卫与 diff
    // 幂等，与 hideEvent 双冲安全；ctx_.on_edited 闭包有 QPointer 守护。
    onEdited();
    if (editor_) {
        editor_->setPaths({}); // 摘曲线防销毁序竞态（QPainter 视口，无 GL 资源）
        editor_ = nullptr;
    }
}

// ---------------------------------------------------------------------------
// 可见性驱动轮询（同 Curve2D/3D）
// ---------------------------------------------------------------------------
void Curve1DClipSection::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (poll_) poll_->start();
}

void Curve1DClipSection::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (poll_) poll_->stop();
    onEdited(); // 隐藏前把未落定的编辑冲掉（页签切走的瞬间兜底）
}

// ---------------------------------------------------------------------------
// 【ClipSectionInterface】宿主广播灌值（模型→面板向）
// ---------------------------------------------------------------------------
void Curve1DClipSection::refreshFromClip(const ms::Clip* clip) {
    if (!clip) return; // 签名已类型化（P3-B），无需 static_cast 还原
    refreshFrom(clip->clip_data);
}

// ---------------------------------------------------------------------------
// 「测试发送」（Curve2D/3D 同源）
// ---------------------------------------------------------------------------
void Curve1DClipSection::onSendTest() {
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
// 组合状态 → 紧凑 JSON（{"points","closed","messages"}；closed 恒 false）
// 【审计 ARC-6】本 Section 对 clip_data 独占且整体覆盖：写回以本 JSON
// 整体替换片段域，第三方键（迁移工具/未来版本追加）不保留——勿从其他
// 写入方向 clip_data 塞键。
// ---------------------------------------------------------------------------
QString Curve1DClipSection::currentJson() const {
    QJsonObject obj;
    obj[QStringLiteral("points")] = path_.toJson();
    obj[QStringLiteral("closed")] = false; // 函数曲线无闭合语义（格式同构保留键）
    if (list_) obj[QStringLiteral("messages")] =
        list_->save()[QStringLiteral("messages")].toArray();
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

// ---------------------------------------------------------------------------
// clip_data → 曲线 + 消息表灌值（三态，【2026-12-07 审计 ARC-2】）：
//   空串 = 新建片段默认初始化（正当路径，默认曲线 + 清空列表）；
//   非空但解析失败 = 存档损坏——保 UI 现值 + 日志留证、不更新快照，
//   轮询 diff 因此不触发写回（磁盘数据不被默认曲线静默覆写）；
//   解析成功 = 正常灌值 + diff 快照更新（normalizeCurve1D 归一 + fitY）
// ---------------------------------------------------------------------------
void Curve1DClipSection::refreshFrom(const std::string& json) {
    const QString q = QString::fromStdString(json);
    if (q == last_json_) return; // 内容未变：不重灌（防回环 + 保编辑焦点）

    const QJsonDocument doc = QJsonDocument::fromJson(q.toUtf8());
    if (!q.isEmpty() && !doc.isObject()) { // 损坏存档：保现值不覆写
        qWarning() << "Curve1DClipSection: clip_data parse failed, keeping panel values:"
                   << q.left(120);
        return;
    }
    last_json_ = q;

    const QJsonObject obj = doc.isObject() ? doc.object() : QJsonObject();
    {
        const QSignalBlocker block_path(&path_); // 防灌值信号回环（防御性）
        path_.fromJson(obj[QStringLiteral("points")].toArray(),
                       /*closed=*/false);
        normalizeCurve1D(&path_); // X 升序 + 钳 0~1 + 强制开放（载入归一）
    }
    if (list_) {
        const QSignalBlocker block_list(list_); // 列表无对外信号，防御性包裹
        list_->load(obj);
    }
    if (editor_) editor_->fitY(); // Y 轴适配新曲线值域
    syncEditors();
}

// ---------------------------------------------------------------------------
// 轮询落点（Curve2D/3D 同源）
// ---------------------------------------------------------------------------
void Curve1DClipSection::onEdited() {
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
void Curve1DClipSection::syncEditors() {
    if (!x_edit_ || !y_edit_) return;
    const int index = path_.selectedIndex();
    const bool enabled = index >= 0 && index < path_.points().size();
    x_edit_->setEnabled(enabled);
    y_edit_->setEnabled(enabled);
    if (!enabled) return;
    const QVector3D point = path_.points().at(index);
    const QSignalBlocker block_x(x_edit_);
    const QSignalBlocker block_y(y_edit_);
    x_edit_->setValue(double(point.x()) * 100.0); // 数据 0~1 → 显示 0~100
    y_edit_->setValue(double(point.y()));
}

void Curve1DClipSection::onAxisEdited() {
    const int index = path_.selectedIndex();
    if (index < 0 || index >= path_.points().size()) return;
    // 【2026-12-07 审计 ARC-4】邻域钳制对齐编辑器拖拽语义（Curve1DEditor 同款）：
    // 先钳 X 再 setPoint，不走 normalizeCurve1D 全量排序——排序会让
    // selectedIndex 身份漂移（数值输入越过相邻点时编辑框瞬移到别的点），
    // 且 std::sort 不稳定在等值 X 时次序抖动。载入路径 normalize 不变。
    const auto pts = path_.points();
    float x = float(x_edit_->value() / 100.0); // 显示 0~100 → 数据 0~1
    const float eps = 0.001f;
    if (index > 0)
        x = std::max(x, pts.at(index - 1).x() + eps);
    if (index < pts.size() - 1)
        x = std::min(x, pts.at(index + 1).x() - eps);
    x = std::clamp(x, 0.0f, 1.0f);
    path_.setPoint(index, QVector3D(x, float(y_edit_->value()),
                                    0.0f)); // z 恒 0（1D 语义）
}

// ---------------------------------------------------------------------------
// 消息求值发送（测试发送路径）：逐条按当前包络取值——
//   * 表达式留空 → List [value]（1D 投影）
//   * "[..." 开头 → with(Math) 列表求值（$value/$percent/$frame 注入）
//   * Int/Float → 求值取整/取实；String → 原文直发
// 与 SendScheduler 播放链同构（发送入口同为 parseOSC）。
// ---------------------------------------------------------------------------
void Curve1DClipSection::sendMessagesAtFraction(double fraction) {
    const double value = curve1DValueAt(&path_, fraction);

    QJSEngine engine;
    engine.globalObject().setProperty(QStringLiteral("$percent"), fraction);
    engine.globalObject().setProperty(QStringLiteral("$frame"), 0);
    engine.globalObject().setProperty(QStringLiteral("$value"), value);

    QVariantList value_list;
    value_list << value;

    const int count = list_ ? list_->count() : 0;
    for (int i = 0; i < count; ++i) {
        OSCMessageItemWidget* widget = list_->item(i);
        if (!widget || widget->getAddress().trimmed().isEmpty()) continue;
        OSCMessage message = widget->getMessage();
        const QString expression = widget->getExpression().trimmed();
        if (expression.isEmpty()) {
            message.type = QStringLiteral("List");
            message.value = value_list;
        } else if (expression.startsWith(QLatin1Char('['))) {
            message.type = QStringLiteral("List");
            // 【审计 ARC-9】信任边界：表达式来自场景文件，with(Math) 为全权 JS——
            // 与 Control/Mapping 既有口径一致，仅限可信工程文件（离线桌面工具）。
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
}

// ---------------------------------------------------------------------------
// 播放头回显（宿主 40ms tick / 拖播放头事件连发经 panel_refs_ 按名调用）：
// 播放头 ∈ [start, start+duration] → 编辑器播放头。纯显示——不写回、
// 不发消息。区间外不更新（保留末次显示）。
// 【CPU 治理】三闸同 Curve2D/3D（25ms 节流 + fraction 短路 + 上游过滤）。
// ---------------------------------------------------------------------------
void Curve1DClipSection::refreshPlayhead(qint64 now_us) {
    if (!editor_ || now_us < 0) return;
    const Clip* c = boundClip();
    if (!c) return; // 片段已删：显示冻结（同宿主广播既有语义）
    const qint64 st = c->start_us;
    const qint64 du = c->duration_us; // duration_us 已是 int64_t（审计 STD-5：冗余 cast 删）
    if (du <= 0) return;
    if (now_us < st || now_us > st + du) return; // 区间外：保留末次显示

    // ---- 25ms 节流闸（值成员计时器；窗口内记 pending 等闸后补尾帧）----
    if (!echo_gate_.isValid()) echo_gate_.start(); // 首用启动（审计 ARC-8：原懒建指针每开面板泄漏一个）
    if (echo_gate_.elapsed() < 25) {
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
            echo_timer_->start(25 - int(echo_gate_.elapsed()) + 1);
        return;
    }
    echo_gate_.restart();
    pending_echo_us_ = -1;

    const double fraction = double(now_us - st) / double(du);
    if (std::abs(fraction - last_echo_fraction_) < 1.0e-6) return; // 静止短路
    last_echo_fraction_ = fraction;

    editor_->setPlaybackFraction(fraction);
}

} // namespace ms
