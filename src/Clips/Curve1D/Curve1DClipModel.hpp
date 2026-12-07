// ============================================================================
//  Curve1DClipModel —— Curve1D 一维函数曲线片段模型（src/Clips/Curve1D/）
//
//  【2026-12-07 曲线三维分化（用户定案）】自 Curve3D（原 Curve）派生：
//  一维值曲线 y = f(progress)——X 轴即片段内进度（0~1），Y 轴即输出值
// （DAW 包络/自动化语义；Fritsch-Carlson 单调插值不过冲）。输出单值，
//  表达式经 $value 取用。模型同收敛为【纯时间轴块】（曲线形状与实时播放
//  位置全在属性面板 Curve1DClipSection/Curve1DEditor 查看）。
//
//  数据格式（clip_data，与节点体系 save() 兼容）：
//    points   = CurvePath::toJson()（[[x,y,z],…]，x=进度 0~1、y=值、z 恒 0；
//               载入后 normalizeCurve1D 归一：X 升序 + 钳制 0~1 + 强制开放）
//    closed   = 恒 false（函数曲线无闭合语义；格式兼容保留键）
//    messages = OSCMessageListWidget::save()["messages"]（与 Control/
//               Mapping 同格式；address/type/value，value 为表达式原文）
// ============================================================================

#pragma once

#include <QColor>
#include <QPainter>

#include "SceneClipModel.hpp"

class Curve1DClipModel : public SceneClipModel {
    Q_OBJECT
public:
    Curve1DClipModel(qint64 startUs, QObject* parent = nullptr)
        : SceneClipModel(startUs, "Curve1D", {}, parent) {
        RESIZEABLE  = true;  // 曲线片段 = 时间区间语义（区间内逐帧取值）
        EMBEDWIDGET = false;
        SHOWBORDER  = false; // 【2026-11-27 用户定案】所有片段无边框
        // 与曲线家族同默认色（标题区分维度）
        setColor(QColor(0x3a, 0x86, 0xff));
    }

    /// 【AbstractClipModel】工作副本业务数据镜像：Curve1D 无模型侧镜像需求
    ///（曲线/消息的消费方 = Curve1DClipSection 编辑区 + SendScheduler 播放
    /// 快照，均直读工作副本 clip_data）——空实现保留 override 契约。
    void setClipPayload(const QString& json) override {
        Q_UNUSED(json);
    }

    /// 片段绘制：基类背景 + 标题（曲线预览不上时间轴块——曲线形状与
    /// 播放位置在属性面板 Curve1DEditor 查看）
    void paint(QPainter* painter, const QRect& rect, bool selected) const override {
        drawBackground(painter, rect, selected);
        drawTitle(painter, rect);
    }
};
