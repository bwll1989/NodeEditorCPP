#pragma once

// ─── 副本同步哨兵（2026-12-07 审计 RED-1；曲线三维分化五份同源）──────
// 本文件是有意副本（五份：src/Clips/Curve3D/（权威）/ src/Clips/Curve2D/
// / src/Clips/Curve1D/ / src/Nodes/CurvesNode/Core/ / src/Nodes/TimeLineNode/）。
// 权威版本 V2（幽灵色 int 截断改 qRound，审计 STD-12），同步日期 2026-12-07。
// ⚠ 改任一份必须五份同步（逐位）；校验：
// python tools/audit/check_curve_copies.py（漂移即非零退出）。
#include <QColor>

/**
 * 曲线家族统一调色板（Curve1D/2D/3D 共用）：
 * 图例色带、选中曲线、幽灵曲线（暗化）全部取自本表——保证
 * 「图例颜色 = 曲线颜色」一一对应。改色只改这里，三家自然同步。
 */
inline QColor curvePaletteColor(int index)
{
    static const QColor palette[] = {
        QColor(232, 48, 82),     // 红
        QColor(62, 178, 96),     // 绿
        QColor(70, 130, 230),    // 蓝
        QColor(244, 156, 48),    // 橙
        QColor(178, 96, 220),    // 紫
        QColor(52, 188, 188),    // 青
        QColor(226, 96, 152),    // 玫红
        QColor(168, 158, 60),    // 橄榄
    };
    constexpr int count = int(sizeof(palette) / sizeof(palette[0]));
    return palette[((index % count) + count) % count];
}

/** 幽灵曲线用：调色板色暗化压灰，保持可辨但弱于选中曲线。 */
inline QColor curveGhostColor(int index)
{
    const QColor base = curvePaletteColor(index);
    // qRound 四舍五入（V2，审计 STD-12）：int 截断恒向下偏暗，round 后与设计值一致
    return QColor(qRound(base.red() * 0.45),
                  qRound(base.green() * 0.45),
                  qRound(base.blue() * 0.45));
}
