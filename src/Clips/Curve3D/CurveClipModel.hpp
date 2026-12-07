// ============================================================================
//  CurveClipModel —— Curve 曲线片段模型（src/Clips/Curve/）
//
//  【2026-12-07 片段移植】自节点体系 curveclipmodel.hpp（Clips::CurveClipModel
//  ，NodeClipDelegateModel 帧域）移植为 SceneClipModel（μs 域）子类——移植
//  范式与 Artnet/Mapping（2026-11-15）同款。
//
//  定位：三维运动曲线片段。本模型收敛为【纯时间轴块】（用户定案 14:53：
//  片段上不显示曲线——曲线形状与实时播放位置全在属性面板专属区
//  CurveClipSection/CurveViewport 查看）：
//    * 外观 = 基类背景 + 标题（蓝块 #3a86ff，可拖拽调长）；
//    * setClipPayload 保留 override（基类契约）但零镜像——数据消费方为
//      编辑区 Section（写回）与播放期调度器（SendScheduler 快照直读工作
//      副本 clip_data），模型层无预览需求。
//  不绑定素材（asset_id 恒空）；无画布呈现（SceneCanvasWidget 不消费该
//  类型）。几何/标题走基类。
//
//  数据格式（clip_data，与节点体系 save() 兼容）：
//    points   = CurvePath::toJson()（[[x,y,z],…]，用户未编辑前可缺省）
//    closed   = 闭合曲线（bool，缺省 false）
//    messages = OSCMessageListWidget::save()["messages"]（与 Control/
//               Mapping 同格式；address/type/value，value 为表达式原文）
// ============================================================================

#pragma once

#include <QColor>
#include <QPainter>

#include "SceneClipModel.hpp"

class CurveClipModel : public SceneClipModel {
    Q_OBJECT
public:
    CurveClipModel(qint64 startUs, QObject* parent = nullptr)
        : SceneClipModel(startUs, "Curve3D", {}, parent) {
        RESIZEABLE  = true;  // 曲线片段 = 时间区间语义（区间内逐帧取值）
        EMBEDWIDGET = false;
        SHOWBORDER  = false; // 【2026-11-27 用户定案】所有片段无边框
        // 与节点体系 CurveClipModel 同默认色（区别于指令蓝/音频紫/映射玫红）
        setColor(QColor(0x3a, 0x86, 0xff));
    }

    /// 【AbstractClipModel】工作副本业务数据镜像：Curve 无模型侧镜像需求
    /// （曲线/消息的消费方 = CurveClipSection 编辑区 + SendScheduler 播放
    /// 快照，均直读工作副本 clip_data）——空实现保留 override 契约。
    void setClipPayload(const QString& json) override {
        Q_UNUSED(json);
    }

    /// 片段绘制：基类背景 + 标题（曲线预览不上时间轴块——用户定案，
    /// 曲线形状与播放位置在属性面板 CurveViewport 查看）
    void paint(QPainter* painter, const QRect& rect, bool selected) const override {
        drawBackground(painter, rect, selected);
        drawTitle(painter, rect);
    }
};
