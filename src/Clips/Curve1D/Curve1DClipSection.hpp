// ============================================================================
//  Curve1DClipSection —— Curve1D 一维函数曲线片段专属编辑区（函数包络图 +
//  输出消息表）
//
//  【2026-12-07 曲线三维分化】结构对齐 Curve2D/Curve3D 的 ClipSection
// （结构副本）：差异仅在三处——
//    * 视口 = Curve1DEditor（QPainter 函数图 y=f(progress)；X 轴恒为完整
//      周期，刻度按 进度×周期 显示实际秒数；非 GL，无 releaseResources）；
//    * 轴编辑 = X（进度 0~1，钳制）+ Y（值）；无「闭合」选项（函数曲线
//      无闭合语义，normalizeCurve1D 强制开放）；
//    * 输出投影 = 单值（表达式可用 $value/$percent/$frame；留空 = 发送
//      列表 [value]）。
//  其余（800ms 轮询 diff 写回 / on_edited 落定 / 测试发送 / 播放头回显
//  三闸节流）与 Curve2D/Curve3D 同源同约定——改动三区须同步（结构副本）。
// ============================================================================

#pragma once

#include <string>

#include <QWidget>

#include "AbstractClipInterface.h"      // ClipSectionInterface（宿主广播接口）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（编辑上下文）
#include "model/SceneModel.hpp"
#include "CurvePath.hpp"                // 插件自包含副本（源出节点体系）

class QElapsedTimer;                   // 全局 Qt 类（播放头回显节流闸）
class QGroupBox;
class QLabel;
class QPushButton;
class QTimer;
class Curve1DEditor;                   // 同目录（一维函数图编辑器）
class FloatDragValueWidget;            // GUIElements（轴值拖动编辑）
class OSCMessageListWidget;            // 全局命名空间类（OscListWidget 库）

namespace ms {

/// Curve1D 片段专属编辑区：一维函数包络编辑 + 输出消息表（800ms 轮询
/// diff 写回内化 + on_edited 落定 + 测试发送）。生命周期：作为
/// ClipPropertyPanel::appendSection 的子控件由 Qt 父子关系管理（随面板
/// 销毁）；ctx 内指针由宿主保证覆盖本控件存活期。
class Curve1DClipSection : public QWidget, public ClipSectionInterface {
    Q_OBJECT
    Q_INTERFACES(ClipSectionInterface)
public:
    /// \param ctx    编辑上下文（工作副本片段指针 + 编辑落定回调；
    ///               Curve1D 无素材，scene 仅随载荷携带、本区块不用）
    /// \param parent Qt 父控件（= 承载面板 ClipPropertyPanel）
    explicit Curve1DClipSection(const ClipSectionContext& ctx,
                                QWidget* parent = nullptr);

    /// 视口先摘曲线（防成员销毁序竞态；连接随 QObject 析构自动断开，
    /// 此处为显式卫生清理）
    ~Curve1DClipSection() override;

    /// 【ClipSectionInterface】宿主广播灌值（模型→面板向）：\p clip 为
    /// const ms::Clip*——按其 clip_data（points/closed/messages）现灌
    /// 曲线与消息表（灌后 normalizeCurve1D 归一 + 周期同步 + fitY）。
    /// 与轮询共用 diff 快照：内容相同即跳过（防回环）。
    void refreshFromClip(const ms::Clip* clip) override;

private slots:
    /// 「测试发送」：先 diff 写回落定，再按 fraction=0.5 求值一帧发送
    void onSendTest();

public slots:
    /// 【播放头回显】宿主经 panel_refs_ 注册表按名动态调用（插件边界，
    /// 适配器不 include 本头——QMetaObject::invokeMethod 鸭子分派）：
    /// 播放头 ∈ 片段区间 → 编辑器播放头 + readout 输出值同步。
    /// 区间外不更新（保留最后位置显示）；不写回不发消息（纯显示）。
    /// 25ms 节流闸 + 单发补尾帧 + fraction 短路（CPU 治理同 Curve2D/3D）。
    void refreshPlayhead(qint64 now_us);

protected:
    /// 可见性驱动轮询：显示启动 / 隐藏停止 + 隐藏前冲掉未落定编辑
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    /// 当前组合状态 → 紧凑 JSON 串（{"points","closed","messages"}；
    /// closed 恒 false——函数曲线无闭合语义，键保留只为三态格式同构）
    QString currentJson() const;
    /// clip_data JSON → 曲线 + 消息表灌值（QSignalBlocker 包裹；
    /// normalizeCurve1D 归一 + fitY；更新 diff 快照）——空串/解析失败 =
    /// 默认曲线 + 清空列表
    void refreshFrom(const std::string& json);
    /// 轮询落点：组合 JSON ≠ 快照 → 直写 clip->clip_data +
    /// on_edited 落定（宿主 sceneEdited + 自动下发 + 广播灌值——广播
    /// 回到本区时 diff 相同跳过，无回环）
    void onEdited();
    /// 编辑器周期同步：片段时长（秒）→ Curve1DEditor::setPeriod
    ///（X 轴时间刻度换算基准；duration 变更经宿主广播到达时刷新）
    void syncPeriod();
    /// 【2026-11-15 悬垂修复同源】工作副本片段现查：clip 存于
    /// vector<Clip>，片段增删会搬移元素——优先走宿主注入的 clip_lookup
    /// 实时定位，无 lookup 时兜底工厂时刻指针。
    Clip* boundClip();
    const Clip* boundClip() const;
    /// 同步轴编辑器/点号标签到当前选中点（selectionChanged/curveChanged）
    void syncEditors();
    /// 轴编辑器改动 → 写回选中点（X 钳 0~1 + normalizeCurve1D 保序）
    void onAxisEdited();
    /// 单条消息按 fraction 求值发送（测试发送路径；与播放期调度器同
    /// 语义：表达式空 = List [value]，非空 = 注入 $value/$percent/$frame
    /// 后按类型求值）
    void sendMessagesAtFraction(double fraction);

    // ---- 控件（objectName = 测试定位锚）--------------------------------------
    Curve1DEditor*        editor_    = nullptr; ///< curveEditor：函数包络编辑器
    QLabel*               point_label_ = nullptr; ///< 选中点号（点 N/未选择）
    FloatDragValueWidget* x_edit_ = nullptr;      ///< X（进度 0~1）编辑
    FloatDragValueWidget* y_edit_ = nullptr;      ///< Y（值）编辑
    QLabel*               readout_ = nullptr;     ///< 播放头处输出只读
    OSCMessageListWidget* list_     = nullptr;     ///< curveMessages：输出消息表
    QPushButton*          send_btn_ = nullptr;     ///< curveSend：测试发送

    // ---- 状态 -----------------------------------------------------------------
    ClipSectionContext ctx_;   ///< 编辑上下文（值拷贝；指针语义见头部注释）
    CurvePath  path_;          ///< 曲线数据（编辑器编辑对象；本区块持有）
    QString    last_json_;     ///< 上次写回/灌值内容快照（diff 防回环）
    QTimer*    poll_ = nullptr; ///< 800ms 轮询定时器（仅可见时启动）

    // ---- 播放头回显节流（同 Curve2D/3D CPU 治理）------------------------------
    QElapsedTimer* echo_gate_ = nullptr; ///< 节流计时（懒建）
    QTimer*  echo_timer_ = nullptr; ///< 单发补尾帧（懒建；窗口内 pending 触发）
    qint64   pending_echo_us_ = -1; ///< 节流窗口内待补的播放头（-1 = 无）
    double   last_echo_fraction_ = -1.0; ///< 上次已回显 fraction（静止短路）
};

} // namespace ms
