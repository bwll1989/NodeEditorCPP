# ============================================================================
#  Curve3D 曲线片段插件（curve3d.plugin，原 Curve 改名 2026-12-07）——结构对齐节点插件基准（每插件独立
#  CMakeLists，2026-11-15 用户定案「片段实现与节点同构」）。
#  构建/输出/链接约定详见 ../Video/CMakeLists.txt 头注释（六片段同款）。
#  专属编辑区依赖（Curve）：MediaCore（ClipSectionContext）+
#  GUIElements（FloatDragValueWidget 坐标编辑）+ OscListWidget（OSC 消息
#  列表控件——其 Qml 依赖是 PRIVATE 链不传播，插件 TU 需要头路径自链）+
#  StatusContainer（parseOSC 发送入口）+ CurvePath/CurveViewport 自包含
#  副本（整份复制自 TimeLineNode，对齐 CurvesNode/Core 先例）。
#  Qt OpenGL/OpenGLWidgets：CurveViewport 为 QOpenGLWidget 视口（节点侧
#  TimeLineNode 同款链接）。
# ============================================================================
cmake_minimum_required(VERSION 3.10)

set(Module_Name "plugin_curve3d")

project(${Module_Name})

add_library(${Module_Name} MODULE
        CurvePath.hpp
        CurvePath.cpp
        CurvePalette.hpp
        CurveViewport.hpp
        CurveViewport.cpp
        CurveClipModel.hpp
        CurveClipSection.hpp
        CurveClipSection.cpp
        PluginDefinition.hpp
        PluginDefinition.cpp)

set_target_properties(${Module_Name} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "curve3d"
        SUFFIX ".plugin"
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        RUNTIME_OUTPUT_DIRECTORY "${TIMELINE_PLUGIN_OUTPUT_DIRECTORY}"
        LIBRARY_OUTPUT_DIRECTORY "${TIMELINE_PLUGIN_OUTPUT_DIRECTORY}"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/archive/TimeLine")

target_link_libraries(${Module_Name} PRIVATE
        BaseClass
        MediaCore
        GUIElements
        OscListWidget
        StatusContainer
        Qt${QT_VERSION_MAJOR}::Core
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Widgets
        Qt${QT_VERSION_MAJOR}::Qml
        Qt${QT_VERSION_MAJOR}::OpenGL
        Qt${QT_VERSION_MAJOR}::OpenGLWidgets)
