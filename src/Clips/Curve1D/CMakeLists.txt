# ============================================================================
#  Curve1D 片段插件（curve1d.plugin，2026-12-07 曲线三维分化）——结构对齐
#  Curve2D/Curve3D 插件基准（每插件独立 CMakeLists，2026-11-15 用户定案
#  「片段实现与节点同构」）。构建/输出/链接约定详见 ../Video/CMakeLists.txt
#  头注释。专属编辑区依赖（Curve1D）：MediaCore（ClipSectionContext）+
#  GUIElements（FloatDragValueWidget 坐标编辑）+ OscListWidget（OSC 消息
#  列表控件——其 Qml 依赖是 PRIVATE 链不传播，插件 TU 需要头路径自链）+
#  StatusContainer（parseOSC 发送入口）+ CurvePath/Curve1DCore/
#  Curve1DEditor 自包含副本（CurvePath 整份复制自节点体系；Curve1DCore/
#  Curve1DEditor 复制自 CurvesNode/Core——Fritsch-Carlson 单调插值 +
#  QPainter 函数图视口，非 GL 无需 OpenGL 链接）。
# ============================================================================
cmake_minimum_required(VERSION 3.10)

set(Module_Name "plugin_curve1d")

project(${Module_Name})

add_library(${Module_Name} MODULE
        CurvePath.hpp
        CurvePath.cpp
        CurvePalette.hpp
        Curve1DCore.hpp
        Curve1DCore.cpp
        Curve1DEditor.hpp
        Curve1DEditor.cpp
        Curve1DClipModel.hpp
        Curve1DClipSection.hpp
        Curve1DClipSection.cpp
        PluginDefinition.hpp
        PluginDefinition.cpp)

set_target_properties(${Module_Name} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "curve1d"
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
        Qt${QT_VERSION_MAJOR}::Qml)
