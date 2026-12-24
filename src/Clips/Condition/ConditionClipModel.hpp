// ============================================================================
//  ConditionClipModel —— Condition 条件跳转片段模型（src/Clips/Condition/）
//
//  【2026-12-24 立项；同日多规则化→switch…case…default→条件=JS 表达式】
//  条件分支跳转片段：播放头到达（上升沿）**不停留**，以单一状态地址为
//  switch 判别子（StatusContainer 现值，求值现场注入 JS 全局 $input），
//  对条件表自上而下逐条求值（QJSEngine，Condition 节点同源语法）——
//  首条成立的条件跳其目标，全不成立走 default 分支（各自可选 marker /
//  回到起点 / 不跳转直行）。基于 Jump 扩展
//  （Gate 拆分家族第三员：Wait=暂停、Jump=直跳、Condition=条件二分跳）。
//
//  与 Jump 同构：无媒体文件、无画布呈现（asset_id 恒空，SceneLoader
//  no_media_clip 豁免 + SceneCanvasWidget 跳过收集）；检测挂宿主适配器
//  播放头推进链（上升沿 + 250ms 步长护栏 fail-open），执行 = 按条件结果
//  选分支 → 控制器 handleSeekTo（与手动拖播放头同一入口）。
//
//  配置存储 ms::Clip.clip_data（pb field 13）：
//    {"address":"/x/y",
//     "rules":[{"expr":"$input > 5","targetUs":us,"targetName":"…"}, …],
//     "defaultUs":us,"defaultName":"…"}
//  —— 单地址 = switch 判别子（$input）；条件表自上而下首条成立者生效；
//  targetUs/defaultUs < 0 = 不跳转（继续播放）。旧单条件扁平域、中间态
//  per-rule address 域与 v3 op+value 域读入即迁移（op+value 组装为等义
//  JS 表达式；面板与执行链双端）。零 proto 变更零安卓同步。
//
//  【块面文字 2026-12-24 用户定案】备注名优先，空 = 片段类型字面 COND
//  （与其他片段一致，不显示条件表达式——配置只在属性面板看）；模型不
//  镜像 clip_data（无 setClipPayload override，业务消费在宿主求值链）。
//
//  默认色琥珀棕 #8D6E63（条件分支语义；避开视频橙/Trigger 蓝/文本黄/
//  Wait 绿/Jump 砖红/Mapping 玫红/音频紫/青系/Curve 蓝系）。绘制复用
//  Control 2026-11-25 七轮迭代定稿的 L 形角标。
// ============================================================================

#pragma once

#include <QPainter>
#include <QString>

#include "SceneClipModel.hpp"

class ConditionClipModel : public SceneClipModel {
    Q_OBJECT
public:
    ConditionClipModel(qint64 startUs, QObject* parent = nullptr)
        : SceneClipModel(startUs, "Condition", {}, parent) {
        RESIZEABLE  = false; // 定长：条件判定点语义（长度仅用于时间轴占位与上升沿判定）
        EMBEDWIDGET = false;
        SHOWBORDER  = false;
        setColor(QColor(0x8D, 0x6E, 0x63)); // 琥珀棕（条件分支语义）
    }

    /// 片段块文字：备注名优先；无备注 = 片段类型字面 COND
    ///（【2026-12-24 用户定案】与其他片段一致——不显示条件表达式；
    /// 条件配置只在属性面板看）
    QString conditionDisplayText() const {
        const QString note = noteName();
        if (!note.isEmpty()) return note;
        return QStringLiteral("COND");
    }

    /// 片段绘制：复用 Control 定稿的 L 形角标（Jump 同款）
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
        const int text_full_w = fm.horizontalAdvance(conditionDisplayText());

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
            conditionDisplayText(), Qt::ElideRight, qMax(0, bar.width() - 10));
        if (!text.isEmpty())
            painter->drawText(bar.adjusted(5, 0, -5, 0),
                              Qt::AlignCenter, text);
        painter->restore();  // 恢复状态
    }
};
