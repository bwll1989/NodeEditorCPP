// ============================================================================
//  WaitClipModel —— Wait 等待片段模型（src/Clips/Wait/）
//
//  【2026-12-07 立项（Gate 拆分定案）】演出等待片段：播放头到达后**原地
//  暂停**（单源时钟冻结——视频/DMX/OSC/display 全下游自动停）。等待即暂
//  停：放行=播放键/空格（handlePlay 武装态清武装续行，与常规播放同一语
//  义，无独立 GO 键/OSC 地址）。由 Gate（wait/waitJump/jump 三模式）拆
//  分而来——waitJump 混合模式撤销（用户定案：两件事拆两个片段，各司其
//  职；跳转见 Jump 片段）。
//
//  与 Trigger（原 Control）同构：无媒体文件、无画布呈现（asset_id 恒空，
//  SceneLoader no_media_clip 豁免 + SceneCanvasWidget 跳过收集）；检测挂
//  宿主适配器播放头推进链（上升沿 + 250ms 步长护栏 fail-open），执行在
//  TimelinePlaybackController（pause + armed 状态机）。
//
//  配置存储 ms::Clip.clip_data（pb field 13）：{"timeoutUs":N}——
//  N = hold 最长保持秒→μs，0 = 不限（操作员漏按 GO 的防呆自动放行）。
//  零 proto 变更零安卓同步。
//
//  默认色绿 #3CB371（原 Gate 色；流控/等待语义）。绘制复用 Control
//  2026-11-25 七轮迭代定稿的 L 形角标（窄块定长片段唯一可辨形态）。
// ============================================================================

#pragma once

#include <QPainter>

#include "SceneClipModel.hpp"

class WaitClipModel : public SceneClipModel {
    Q_OBJECT
public:
    WaitClipModel(qint64 startUs, QObject* parent = nullptr)
        : SceneClipModel(startUs, "Wait", {}, parent) {
        RESIZEABLE  = false; // 定长：等待点语义（长度仅用于时间轴占位与上升沿判定）
        EMBEDWIDGET = false;
        SHOWBORDER  = false;
        setColor(QColor(0x3C, 0xB3, 0x71)); // 绿（等待/流控语义）
    }

    /// 片段绘制：复用 Control 定稿的 L 形角标（顶部窄竖条贴等待帧 +
    /// 底部横条承载文字；最小视觉宽度延伸不改数据；选中=底色加深无边线）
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
        const int text_full_w = fm.horizontalAdvance(displayText());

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
            displayText(), Qt::ElideRight, qMax(0, bar.width() - 10));
        if (!text.isEmpty())
            painter->drawText(bar.adjusted(5, 0, -5, 0),
                              Qt::AlignCenter, text);
        painter->restore();  // 恢复状态
    }
};
