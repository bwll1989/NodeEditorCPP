// ============================================================================
//  Curve2DClipModel —— Curve2D 二维曲线片段模型（src/Clips/Curve2D/）
//
//  【2026-12-07 曲线三维分化（用户定案）】自 Curve3D（原 Curve，2026-12-07
//  移植）派生：XY 平面曲线（z 分量不参与显示与输出，新增点 z=0——节点
//  体系 Curve2D 同语义），输出 [x, y]。模型同收敛为【纯时间轴块】（曲线
//  形状与实时播放位置全在属性面板 Curve2DClipSection/Curve2DEditor）：
//    * 外观 = 基类背景 + 标题（蓝块 #3a86ff，可拖拽调长）；
//    * setClipPayload 保留 override（基类契约）但零镜像——数据消费方为
//      编辑区 Section（写回）与播放期调度器（SendScheduler 快照直读工作
//      副本 clip_data），模型层无预览需求。
//  不绑定素材（asset_id 恒空）；无画布呈现（SceneCanvasWidget 不消费该
//  类型）。几何/标题走基类。
//
//  数据格式（clip_data，与节点体系 save() 兼容）：
//    points   = CurvePath::toJson()（[[x,y,z],…]，z 恒 0；用户未编辑前可缺省）
//    closed   = 闭合曲线（bool，缺省 false）
//    messages = OSCMessageListWidget::save()["messages"]（与 Control/
//               Mapping 同格式；address/type/value，value 为表达式原文）
// ============================================================================

#pragma once

#include <QColor>
#include <QPainter>

#include "SceneClipModel.hpp"

class Curve2DClipModel : public SceneClipModel {
    Q_OBJECT
public:
    Curve2DClipModel(qint64 startUs, QObject* parent = nullptr)
        : SceneClipModel(startUs, "Curve2D", {}, parent) {
        RESIZEABLE  = true;  // 曲线片段 = 时间区间语义（区间内逐帧取值）
        EMBEDWIDGET = false;
        SHOWBORDER  = false; // 【2026-11-27 用户定案】所有片段无边框
        // 与曲线家族同默认色（3D 同款，标题区分维度）
        setColor(QColor(0x3a, 0x86, 0xff));
    }

    /// 【AbstractClipModel】工作副本业务数据镜像：Curve2D 无模型侧镜像需求
    ///（曲线/消息的消费方 = Curve2DClipSection 编辑区 + SendScheduler 播放
    /// 快照，均直读工作副本 clip_data）——空实现保留 override 契约。
    void setClipPayload(const QString& json) override {
        Q_UNUSED(json);
    }

    /// 片段绘制：基类背景 + 标题（曲线预览不上时间轴块——曲线形状与
    /// 播放位置在属性面板 Curve2DEditor 查看）
    void paint(QPainter* painter, const QRect& rect, bool selected) const override {
        drawBackground(painter, rect, selected);
        drawTitle(painter, rect);
    }
};
