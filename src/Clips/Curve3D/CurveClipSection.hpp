// ============================================================================
//  CurveClipSection —— Curve 曲线片段专属编辑区（三维曲线 + 输出消息表）
//
//  定位（2026-12-07 Curve 片段移植）：随 Curve 片段插件走——宿主经
//  ClipPlugInterface::createPropertySection 工厂加载（ctx =
//  ms::ClipSectionContext*），广播灌值经 ClipSectionInterface::
//  refreshFromClip（qobject_cast 探测）。交互对齐节点体系 CurveClipModel
//  的 clipPropertyWidget（CurvePath + CurveViewport + 轴编辑器 + 消息表）。
//
//  编辑域 = 片段域 ms::Clip.clip_data（JSON，自描述）：
//    {"points":[[x,y,z],…], "closed":bool, "messages":[…]}
//  ——points/closed 来自 CurvePath（viewport 编辑），messages 来自
//  OSCMessageListWidget（与 Control/Mapping 消息表同格式）。随场景 pb
//  分发；播放期 PlaybackSendScheduler 快照直读（表达式求值 + 曲线取值）。
//
//  写回策略（对齐 ControlClipSection/MappingClipSection 同源约定）：
//    * 800ms 轮询 diff（仅面板可见时运行）：当前组合 JSON（曲线 + 消息
//      表）与上次快照不同 → 直写 clip->clip_data + ctx.on_edited 落定；
//    * 「测试发送」点击时立即 diff 写回后按当前曲线位置求值一帧发送
//     （fraction 取 0.5 预览语义——播放期按播放头实时取值）；
//    * refreshFromClip 灌值与轮询共用同一 diff 快照——宿主广播回灌时
//      内容相同即跳过，天然防回环；
//    * 曲线拖拽（curveChanged 高频连发）不经信号直写——统一进轮询
//      diff 合并（避免拖拽期逐 move 落 undo/下发，与滑杆连发折叠同哲学）。
// ============================================================================

#pragma once

#include <string>

#include <QWidget>

#include "AbstractClipInterface.h"      // ClipSectionInterface（宿主广播接口）
#include "model/ClipSectionContext.hpp" // ms::ClipSectionContext（编辑上下文）
#include "model/SceneModel.hpp"
#include "CurvePath.hpp"                // 插件自包含副本（源出节点体系）

class QCheckBox;
class QElapsedTimer;                   // 全局 Qt 类（播放头回显节流闸）
class QGroupBox;
class QLabel;
class QPushButton;
class QTimer;
class CurveViewport;                   // 同目录（三维 GL 曲线视口）
class FloatDragValueWidget;            // GUIElements（轴值拖动编辑）
class OSCMessageListWidget;            // 全局命名空间类（OscListWidget 库）

namespace ms {

/// Curve 片段专属编辑区：三维曲线编辑 + 输出消息表（800ms 轮询 diff 写回
/// 内化 + on_edited 落定 + 测试发送）。生命周期：作为
/// ClipPropertyPanel::appendSection 的子控件由 Qt 父子关系管理（随面板
/// 销毁）；ctx 内指针由宿主保证覆盖本控件存活期。
class CurveClipSection : public QWidget, public ClipSectionInterface {
    Q_OBJECT
    Q_INTERFACES(ClipSectionInterface)
public:
    /// \param ctx    编辑上下文（工作副本片段指针 + 编辑落定回调；
    ///               Curve 无素材，scene 仅随载荷携带、本区块不用）
    /// \param parent Qt 父控件（= 承载面板 ClipPropertyPanel）
    explicit CurveClipSection(const ClipSectionContext& ctx,
                              QWidget* parent = nullptr);

    /// 视口先摘曲线（防成员销毁序竞态；连接随 QObject 析构自动断开，
    /// 此处为显式卫生清理）
    ~CurveClipSection() override;

    /// 【ClipSectionInterface】宿主广播灌值（模型→面板向）：\p clip 为
    /// const ms::Clip*——按其 clip_data（points/closed/messages）现灌
    /// 曲线与消息表。与轮询共用 diff 快照：内容相同即跳过（防回环）。
    void refreshFromClip(const ms::Clip* clip) override;

private slots:
    /// 「测试发送」：先 diff 写回落定，再按 fraction=0.5 求值一帧发送
    void onSendTest();

public slots:
    /// 【播放头回显】宿主经 panel_refs_ 注册表按名动态调用（插件边界，
    /// 适配器不 include 本头——QMetaObject::invokeMethod 鸭子分派）：
    /// 播放头 ∈ 片段区间 → viewport 播放弧段/位置点 + readout 输出值
    /// 同步（节点体系 publishAt 的 viewport/readout 回显同语义）。
    /// 区间外不更新（保留最后位置显示）；不写回不发消息（纯显示）。
    /// 【2026-12-07 CPU 治理】拖动播放头事件连发（可达数百 Hz）直驱
    /// QOpenGLWidget 全量重绘 = CPU 飙升——内部 25ms 节流闸 + 单发补
    /// 尾帧（最终位置必达）；fraction 无变化短路（连 readout setText
    /// 都跳过）。
    void refreshPlayhead(qint64 now_us);

protected:
    /// 可见性驱动轮询：显示启动 / 隐藏停止 + 隐藏前冲掉未落定编辑
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    /// 当前组合状态 → 紧凑 JSON 串（{"points","closed","messages"}）
    QString currentJson() const;
    /// clip_data JSON → 曲线 + 消息表灌值（QSignalBlocker 包裹；
    /// 更新 diff 快照）——空串/解析失败 = 默认曲线 + 清空列表
    void refreshFrom(const std::string& json);
    /// 轮询落点：组合 JSON ≠ 快照 → 直写 clip->clip_data +
    /// on_edited 落定（宿主 sceneEdited + 自动下发 + 广播灌值——广播
    /// 回到本区时 diff 相同跳过，无回环）
    void onEdited();
    /// 【2026-11-15 悬垂修复同源】工作副本片段现查：clip 存于
    /// vector<Clip>，片段增删会搬移元素——优先走宿主注入的 clip_lookup
    /// 实时定位，无 lookup 时兜底工厂时刻指针。
    Clip* boundClip();
    const Clip* boundClip() const;
    /// 同步轴编辑器/点号标签到当前选中点（selectionChanged/curveChanged）
    void syncEditors();
    /// 轴编辑器改动 → 写回选中点（X/Y/Z 共用）
    void onAxisEdited();
    /// 单条消息按 fraction 求值发送（测试发送路径；与播放期调度器同
    /// 语义：表达式空 = List [x,y,z]，非空 = 注入 $percent/$frame/$x/
    /// $y/$z 后按类型求值）
    void sendMessagesAtFraction(double fraction);

    // ---- 控件（objectName = 测试定位锚）--------------------------------------
    CurveViewport*        viewport_  = nullptr; ///< curveViewport：三维曲线视口
    QCheckBox*            closed_box_ = nullptr; ///< curveClosed：闭合曲线
    QLabel*               point_label_ = nullptr; ///< 选中点号（点 N/未选择）
    FloatDragValueWidget* x_edit_ = nullptr;      ///< X 轴编辑
    FloatDragValueWidget* y_edit_ = nullptr;      ///< Y 轴编辑
    FloatDragValueWidget* z_edit_ = nullptr;      ///< Z 轴编辑
    QLabel*               readout_ = nullptr;     ///< 播放头处输出只读
    OSCMessageListWidget* list_     = nullptr;     ///< curveMessages：输出消息表
    QPushButton*          send_btn_ = nullptr;     ///< curveSend：测试发送

    // ---- 状态 -----------------------------------------------------------------
    ClipSectionContext ctx_;   ///< 编辑上下文（值拷贝；指针语义见头部注释）
    CurvePath  path_;          ///< 曲线数据（viewport 编辑对象；本区块持有）
    QString    last_json_;     ///< 上次写回/灌值内容快照（diff 防回环）
    QTimer*    poll_ = nullptr; ///< 800ms 轮询定时器（仅可见时启动）

    // ---- 播放头回显节流（2026-12-07 CPU 治理）--------------------------------
    /// 25ms 闸：窗口内的回显只记 pending，闸后单发补尾帧（最终位置必达）
    /// ——拖播放头事件连发（数百 Hz）被限到 ≤40fps，播放期 33ms tick 天然
    /// 全通过（33 > 25）。QElapsedTimer 计时 + QTimer 单发补帧。
    QElapsedTimer* echo_gate_ = nullptr; ///< 节流计时（懒建）
    QTimer*  echo_timer_ = nullptr; ///< 单发补尾帧（懒建；窗口内 pending 触发）
    qint64   pending_echo_us_ = -1; ///< 节流窗口内待补的播放头（-1 = 无）
    double   last_echo_fraction_ = -1.0; ///< 上次已回显 fraction（静止短路）
};

} // namespace ms
