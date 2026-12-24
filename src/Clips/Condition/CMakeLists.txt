# ============================================================================
#  Condition 条件跳转片段插件（condition.plugin）——结构对齐节点插件基准
#  （每插件独立 CMakeLists）。构建/输出/链接约定详见 ../Video/CMakeLists.txt
#  头注释。依赖：MediaCore（ClipSectionContext）+ GUIElements + StatusContainer
#  （条件源：addresses()/contains()/last() 只读）。纯 Widgets 表单，写 clip_data 域。
# ============================================================================
cmake_minimum_required(VERSION 3.10)

set(Module_Name "plugin_condition")

project(${Module_Name})

add_library(${Module_Name} MODULE
        ConditionClipModel.hpp
        ConditionClipSection.hpp
        ConditionClipSection.cpp
        PluginDefinition.hpp
        PluginDefinition.cpp)

set_target_properties(${Module_Name} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "condition"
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
        StatusContainer
        Qt${QT_VERSION_MAJOR}::Core
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Widgets)
