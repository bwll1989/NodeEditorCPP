// ============================================================================
//  ConditionClipModel —— Condition 条件跳转片段模型（src/Clips/Condition/）
//
//  【2026-12-24 立项】条件分支跳转片段：播放头到达（上升沿）**不停留**，
//  按 StatusContainer 状态现值求值条件——成立跳 met 目标、不成立跳 miss
//  目标（各自可选 marker / 回到起点 / 不跳转直行）。基于 Jump 扩展
//  （Gate 拆分家族第三员：Wait=暂停、Jump=直跳、Condition=条件二分跳）。
//
//  与 Jump 同构：无媒体文件、无画布呈现（asset_id 恒空，SceneLoader
//  no_media_clip 豁免 + SceneCanvasWidget 跳过收集）；检测挂宿主适配器
//  播放头推进链（上升沿 + 250ms 步长护栏 fail-open），执行 = 按条件结果
//  选分支 → 控制器 handleSeekTo（与手动拖播放头同一入口）。
//
//  配置存储 ms::Clip.clip_data（pb field 13）：
//    {"statusAddress":"/x/y","op":"==","value":N,
//     "metUs":us,"metName":"…","missUs":us,"missName":"…"}
//  —— metUs/missUs < 0 = 该分支不跳转（继续播放）。零 proto 变更零安卓同步。
//
//  【clip_data 镜像】setClipPayload 解析配置进模型（幂等 diff）——服务
//  块面文字（"IF 地址 op 值"）。变更后 appearanceChanged → 重绘。
//
//  默认色琥珀棕 #8D6E63（条件分支语义；避开视频橙/Trigger 蓝/文本黄/
//  Wait 绿/Jump 砖红/Mapping 玫红/音频紫/青系/Curve 蓝系）。绘制复用
//  Control 2026-11-25 七轮迭代定稿的 L 形角标。
// ============================================================================

#pragma once

#include <QJsonDocument>
#include <QJsonObject>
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

    /// 【clip_data 镜像】解析配置供块面文字显示（幂等 diff；坏 JSON 保守默认）
    void setClipPayload(const QString& json) override {
        // 解析进临时值（空串/坏 JSON = 默认），与现值比对后才落成员
        //（Jump 同款三态范式——清空可复位显示）
        QString addr, op = QStringLiteral("=="), met_name, miss_name;
        double value = 0.0;
        if (!json.isEmpty()) {
            const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
            if (doc.isObject()) {
                const QJsonObject o = doc.object();
                addr      = o[QStringLiteral("statusAddress")].toString().trimmed();
                op        = o[QStringLiteral("op")].toString(QStringLiteral("=="));
                value     = o[QStringLiteral("value")].toDouble(0.0);
                met_name  = o[QStringLiteral("metName")].toString();
                miss_name = o[QStringLiteral("missName")].toString();
            }
        }
        if (addr == addr_cache_ && op == op_cache_ && value == value_cache_ &&
            met_name == met_cache_ && miss_name == miss_cache_) return; // 幂等
        addr_  = addr;
        op_    = op;
        value_ = value;
        addr_cache_  = addr;
        op_cache_    = op;
        value_cache_ = value;
        met_cache_   = met_name;
        miss_cache_  = miss_name;
        emit appearanceChanged(); // 块面文字变更 → dataChanged 重绘
    }

    /// 片段块文字：备注名优先；无备注 = "IF 地址 op 值"（块面窄，elide 截断）
    QString conditionDisplayText() const {
        const QString note = noteName();
        if (!note.isEmpty()) return note;
        if (addr_.isEmpty()) return QStringLiteral("COND");
        if (op_ == QLatin1String("exists")) return addr_;
        return QStringLiteral("%1 %2 %3").arg(addr_, op_).arg(value_);
    }

    /// 片段绘制：复用 Control 定稿的 L 形角标（Jump 同款，字面换 IF）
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

private:
    // ---- 业务字段（clip_data 镜像；权威在 ms::Clip.clip_data）--------------
    QString addr_;             ///< 观察地址（StatusContainer key）
    QString op_     = "==";    ///< 比较运算符（== != > >= < <= exists）
    double  value_  = 0.0;     ///< 比较目标值
    // ---- 幂等比对镜像（上一轮显示值；setClipPayload diff 用）---------------
    QString addr_cache_, op_cache_ = QStringLiteral("==");
    double  value_cache_ = 0.0;
    QString met_cache_, miss_cache_; ///< 分支 marker 引用名（显示镜像）
};
