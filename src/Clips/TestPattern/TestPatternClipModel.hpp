// ============================================================================
//  TestPatternClipModel —— 测试图调试片段模型（src/Clips/TestPattern/）
//
//  【2026-12-22 调试片段】内置测试图（SMPTE 彩条/灰阶/网格准星/棋盘/
//  滚动条纹/帧计数），程序化渲染无文件——调试投影/显示链路用。
//
//  类型专属模型（默认色 + 类型标志，继承 BaseClass.dll 的 SceneClipModel）：
//    * 砖红色块（与 SceneCanvasWidget::trackKindColor 同组）、可拖拽移动/
//      缩放；
//    * RESIZEABLE=true（时间轴上可拖右缘改时长）、EMBEDWIDGET=false
//     （不内嵌控件编辑器，属性走双击对话框）、SHOWBORDER=false。
// ============================================================================

#pragma once

#include "SceneClipModel.hpp"

class TestPatternClipModel : public SceneClipModel {
    Q_OBJECT
public:
    TestPatternClipModel(qint64 startUs, QObject* parent = nullptr)
        : SceneClipModel(startUs, "TestPattern", {}, parent) {
        RESIZEABLE  = true;   // 时间轴上可拖右缘改时长
        EMBEDWIDGET = false;  // 不内嵌控件编辑器（属性走双击对话框）
        SHOWBORDER  = false;
        setColor(QColor(0xD9, 0x53, 0x3C)); // 砖红（测试图类型色，画布同源）
    }
};
