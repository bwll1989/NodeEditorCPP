// ============================================================================
//  JumpClipModel —— Jump 跳转片段模型（src/Clips/Jump/）
//
//  【2026-12-07 立项（Gate 拆分定案）】演出跳转片段：播放头到达（上升沿）
//  **不停留**，直接跳转到目标 marker（targetUs）——循环/跳段/A-B 结构。
//  由 Gate（wait/waitJump/jump 三模式）拆分而来——waitJump 混合模式撤销
//  （用户定案：等待归 Wait 片段，跳转归 Jump 片段）。
//
//  与 Trigger 同构：无媒体文件、无画布呈现（asset_id 恒空，SceneLoader
//  no_media_clip 豁免 + SceneCanvasWidget 跳过收集）；检测挂宿主适配器
//  播放头推进链（上升沿 + 250ms 步长护栏 fail-open），执行 = 控制器
//  handleSeekTo（seek 全链：会话广播 + 音频重锚 + 预览 + 调度线程 poke，
//  与手动拖播放头同一入口）。
//
//  配置存储 ms::Clip.clip_data（pb field 13）：
//    {"targetUs":N,"targetName":"…"} —— 目标绝对 μs + marker 名（可空）。
//  零 proto 变更零安卓同步。
//
//  【clip_data 镜像】setClipPayload 解析 targetUs/targetName 进模型
//  （幂等 diff；坏 JSON 保守默认）——服务块面文字（"JUMP→名"）。
//  变更后 appearanceChanged → dataChanged 重绘。
//  【2026-12-07 Marker 实体化】标尺旗标已改读模型 markers() 实体（不再
//  派生自 Jump）；Q_INVOKABLE 反射访问器随之删除（零消费者）。
//
//  默认色砖红 #C25B4E（跳转/断点语义；避开视频橙/Trigger 蓝/文本黄/
//  音频紫/图片·Live·Artnet 青系/Mapping 玫红/Wait 绿）。绘制复用
//  Control 2026-11-25 七轮迭代定稿的 L 形角标。
// ============================================================================

#pragma once

#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QString>

#include "SceneClipModel.hpp"

class JumpClipModel : public SceneClipModel {
    Q_OBJECT
public:
    JumpClipModel(qint64 startUs, QObject* parent = nullptr)
        : SceneClipModel(startUs, "Jump", {}, parent) {
        RESIZEABLE  = false; // 定长：跳转点语义（长度仅用于时间轴占位与上升沿判定）
        EMBEDWIDGET = false;
        SHOWBORDER  = false;
        setColor(QColor(0xC2, 0x5B, 0x4E)); // 砖红（跳转/断点语义）
    }

    // ---- 鸭子分派访问器（2026-12-07 Marker 轨道）---------------------------
    // 【2026-12-08 死代码清理】jumpTargetUs/jumpTargetName Q_INVOKABLE 已删
    //——视图旗标改读模型 markers() 实体后零消费者（grep 全仓确认）。

    /// 【clip_data 镜像】解析 targetUs/targetName 供块面文字显示
    void setClipPayload(const QString& json) override {
        QString targetName;
        qint64  targetUs = 0;
        if (!json.isEmpty()) {
            const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
            if (doc.isObject()) {
                const QJsonObject o = doc.object();
                targetUs   = static_cast<qint64>(
                                 o[QStringLiteral("targetUs")].toDouble(0.0));
                targetName = o[QStringLiteral("targetName")].toString();
            }
        }
        if (targetUs == target_us_ && targetName == target_name_) return; // 幂等
        target_us_   = targetUs;
        target_name_ = targetName;
        emit appearanceChanged(); // 块面文字/Marker 旗标变更 → dataChanged 重绘
    }

    /// 片段块文字：备注名优先；无备注 = "JUMP 名"（【2026-12-08 用户定案】
    /// 去掉「跳转→」段——块面窄，短文字才放得下；无名只显示 JUMP）
    QString jumpDisplayText() const {
        const QString note = noteName();
        if (!note.isEmpty()) return note;
        return target_name_.isEmpty() ? QStringLiteral("JUMP")
                                      : QStringLiteral("JUMP %1").arg(target_name_);
    }

    /// 片段绘制：复用 Control 定稿的 L 形角标
    void paint(QPainter* painter, const QRect& rect, bool selected) const override {
        painter->save();  // 保存状态
        painter->setRenderHint(QPainter::Antialiasing);
        const QColor fill = color();

        const int stem_w = 5;
        const int stem_h = rect.height() * 2 / 5;
        const int bar_h  = rect.height() - stem_h;
        QFont font = painter->font();
        font.setPixelSize(qBound(9, bar_h - 4, 12));
        font.setBold(true);
        const QFontMetrics fm(font);
        const int text_full_w = fm.horizontalAdvance(jumpDisplayText());

        const int min_w  = qMin(text_full_w + 16, 120);
        const int body_w = qMax(rect.width(), min_w);

        QPolygonF lshape;
        lshape << QPointF(rect.left(),                 rect.top())
               << QPointF(rect.left() + stem_w,        rect.top())
               << QPointF(rect.left() + stem_w,        rect.top() + stem_h)
               << QPointF(rect.left() + body_w,        rect.top() + stem_h)
               << QPointF(rect.left() + body_w,        rect.bottom() + 1.0)
               << QPointF(rect.left(),                 rect.bottom() + 1.0);

        painter->setPen(QPen(fill, 0)); // pen=填充色即无描边
        painter->setBrush(selected ? fill.darker(150) : fill);
        painter->drawPolygon(lshape);

        const QRect bar(rect.left(), rect.top() + stem_h, body_w, bar_h);
        painter->setFont(font);
        painter->setPen(fill.lightness() > 160 ? QColor(30, 30, 30) : Qt::white);
        const QString text = fm.elidedText(
            jumpDisplayText(), Qt::ElideRight, qMax(0, bar.width() - 10));
        if (!text.isEmpty())
            painter->drawText(bar.adjusted(5, 0, -5, 0),
                              Qt::AlignCenter, text);
        painter->restore();  // 恢复状态
    }

private:
    // ---- 业务字段（clip_data 镜像；权威在 ms::Clip.clip_data）--------------
    qint64  target_us_   = 0;  ///< 跳转目标（绝对 μs）
    QString target_name_;      ///< 目标标记名（Marker 显示）
};
