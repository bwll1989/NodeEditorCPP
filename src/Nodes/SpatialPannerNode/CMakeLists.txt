cmake_minimum_required(VERSION 3.10)

set(Module_Name "SpatialPannerNode")
project(${Module_Name})
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
string(TIMESTAMP BUILD_TS "%Y%m%d")
add_definitions(-DPLUGIN_VERSION="${BUILD_TS}")

# 空间音频对象渲染节点（DBAP）：音频输入 + 位置输入 → N 路扬声器输出。
# 视口（SpeakerLayoutViewport）移植自 CurveViewport 的相机/拾取数学，
# 但数据模型独立（SpeakerLayout），不受曲线家族副本哨兵约束。
add_library(${Module_Name} SHARED
        PluginDefinition.hpp
        PluginDefinition.cpp

        SpeakerLayout.hpp
        SpeakerLayout.cpp
        SpeakerLayoutViewport.hpp
        SpeakerLayoutViewport.cpp
        SpatialPannerWorker.hpp
        SpatialPannerWorker.cpp
        SpatialPannerPanel.hpp
        SpatialPannerPanel.cpp
        SpatialPannerDialog.hpp
        SpatialPannerDialog.cpp
        SpatialPannerDataModel.hpp
)

set_target_properties(${Module_Name} PROPERTIES
        AUTOMOC ON
        AUTORCC ON
        AUTOUIC ON
)

target_link_libraries(${Module_Name} PRIVATE
        Qt${QT_VERSION_MAJOR}::Core
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Widgets
        Qt${QT_VERSION_MAJOR}::OpenGL
        Qt${QT_VERSION_MAJOR}::OpenGLWidgets
        ${QtNodes_LIBRARIES}
        TimestampGenerator
        DataTypes
        PropertyTreeWidget
        StatusContainer
        BaseClass
        GUIElements
)

target_compile_definitions(${Module_Name} PRIVATE UNTITLED_LIBRARY -DNODE_EDITOR_SHARED)
SET_TARGET_PROPERTIES(${Module_Name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${PLUGIN_OUTPUT_DIRECTORY}"
        LIBRARY_OUTPUT_DIRECTORY "${PLUGIN_OUTPUT_DIRECTORY}"
        ARCHIVE_OUTPUT_DIRECTORY "${PLUGIN_OUTPUT_DIRECTORY}"
        PREFIX ""
        SUFFIX ".node")
