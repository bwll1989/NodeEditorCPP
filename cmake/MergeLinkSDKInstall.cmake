# MergeLinkSDK 安装与导出
# 由根 CMakeLists 在目标定义完成后 include。
# 用法：
#   cmake --build <build> --target install-MergeLinkSDK
#   或: cmake --install <build> --prefix <repo>/sdk --component MergeLinkSDK

include(CMakePackageConfigHelpers)
include(GNUInstallDirs)

set(MERGELINK_SDK_EXPORT_NAME MergeLinkSDKTargets)
set(MERGELINK_SDK_CMAKE_DIR "${CMAKE_INSTALL_LIBDIR}/cmake/MergeLinkSDK")

# ---------------------------------------------------------------------------
# 需要进入 EXPORT 的库（含 SHARED 的 PRIVATE 依赖，CMake install(EXPORT) 要求）
# ---------------------------------------------------------------------------
set(_MERGELINK_SDK_EXPORT_TARGETS
    BaseClass
    DataTypes
    StatusContainer
    PropertyTreeWidget
    GUIElements
    AppConfig
    OSCTransmitter
    MediaManger
    TimestampGenerator
    TimeLineBase
)

set(_MERGELINK_SDK_RUNTIME_TARGETS)

foreach(_t ${_MERGELINK_SDK_EXPORT_TARGETS})
    if(NOT TARGET ${_t})
        message(FATAL_ERROR "MergeLinkSDK: missing target ${_t}")
    endif()
endforeach()

install(TARGETS ${_MERGELINK_SDK_EXPORT_TARGETS}
    EXPORT ${MERGELINK_SDK_EXPORT_NAME}
    COMPONENT MergeLinkSDK
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

foreach(_t ${_MERGELINK_SDK_RUNTIME_TARGETS})
    if(TARGET ${_t})
        install(TARGETS ${_t}
            COMPONENT MergeLinkSDK
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_BINDIR}
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        )
    endif()
endforeach()

# ---------------------------------------------------------------------------
# 头文件（保持与源码侧相近的 include 路径）
# ---------------------------------------------------------------------------
install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/AbstractDelegateModel.h"
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/BaseClassExport.h"
    DESTINATION include/Common/BaseClass
    COMPONENT MergeLinkSDK
)

# 时间轴 clip 基类层（2026-11-13 回归合并 BaseClass.dll；第三方 Clip 开发继承用）
# 【2026-11-27 清理】TimeLineStyle（→TimeLineBase）、ClipTimePanel/
# ClipAppearancePanel（→ClipPanelBase）、BasePluginLoader（→TimeLineBase）
# 旧路径引用删除——迁移后本段曾指向不存在文件，install-MergeLinkSDK 直接报错。
install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/AbstractClipModel.hpp"
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/AbstractClipInterface.h"
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/ClipPaintStyle.h"
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/SceneClipModel.hpp"
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/TweenDots.h"
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/TweenPalette.h"
    "${CMAKE_SOURCE_DIR}/src/Common/BaseClass/TimeLineDefines.h"
    DESTINATION include/Common/BaseClass
    COMPONENT MergeLinkSDK
)

# 片段面板库（2026-11-17 迁 src/Common/ClipPanelBase：通用面板/Inspector/
# Tween 区——第三方片段插件的属性 UI 基础，头树随本段分发）
install(DIRECTORY "${CMAKE_SOURCE_DIR}/src/Common/ClipPanelBase/"
    DESTINATION include/Common/ClipPanelBase
    COMPONENT MergeLinkSDK
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
        PATTERN "CMakeLists.txt" EXCLUDE
)

# 时间码定义（2026-11-12 与 AppConfig 原有定义合并，单副本在
# src/Common/AppConfig/TimeCodeDefines.h；AbstractClipModel.hpp 引用
# "Common/AppConfig/TimeCodeDefines.h"，安装树经 include/ 根解析）
# 【2026-11-27 补】OSCMessage.h——StatusContainer.h 头内直接引用
# （第三方片段插件链 StatusContainer → 头依赖即接口依赖）
install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/AppConfig/TimeCodeDefines.h"
    "${CMAKE_SOURCE_DIR}/src/Common/AppConfig/OSCMessage.h"
    DESTINATION include/Common/AppConfig
    COMPONENT MergeLinkSDK
)

install(DIRECTORY "${CMAKE_SOURCE_DIR}/src/Common/DataTypes/"
    DESTINATION include/DataTypes
    COMPONENT MergeLinkSDK
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
        PATTERN "CMakeLists.txt" EXCLUDE
)

# NodeDataList / 音视频环形缓冲头依赖 TimestampGenerator
install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/TimestampGenerator/TimestampGenerator.hpp"
    DESTINATION include/TimestampGenerator
    COMPONENT MergeLinkSDK
)
install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/TimestampGenerator/TimestampGenerator.hpp"
    DESTINATION include/Common/Devices/TimestampGenerator
    COMPONENT MergeLinkSDK
)

install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/StatusContainer/StatusContainer.h"
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/StatusContainer/StatusItem.h"
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/StatusContainer/GlobalEventBus.hpp"
    DESTINATION include/Common/Devices/StatusContainer
    COMPONENT MergeLinkSDK
)
# 兼容 #include "StatusContainer/..."
install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/StatusContainer/StatusContainer.h"
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/StatusContainer/StatusItem.h"
    "${CMAKE_SOURCE_DIR}/src/Common/Devices/StatusContainer/GlobalEventBus.hpp"
    DESTINATION include/StatusContainer
    COMPONENT MergeLinkSDK
)

# 常用 GUI 控件头（IntDrag / FloatDrag / Trigger / Color 等）
install(DIRECTORY "${CMAKE_SOURCE_DIR}/src/Common/GUI/Elements/"
    DESTINATION include/Common/Gui/Elements
    COMPONENT MergeLinkSDK
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
        PATTERN "CMakeLists.txt" EXCLUDE
)
# 兼容 #include "Elements/..."
install(DIRECTORY "${CMAKE_SOURCE_DIR}/src/Common/GUI/Elements/"
    DESTINATION include/Elements
    COMPONENT MergeLinkSDK
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
        PATTERN "CMakeLists.txt" EXCLUDE
)

install(FILES
    "${CMAKE_SOURCE_DIR}/src/Common/GUI/PropertyTreeWidget/PropertyTreeWidget.h"
    DESTINATION include/Common/GUI/PropertyTreeWidget
    COMPONENT MergeLinkSDK
)

# 【2026-11-12】旧 QtTimeLine 安装段已删；【2026-11-13】clip 基类随 BaseClass.dll 分发。

# QtNodes 公共头 + 必要 internal（AbstractDelegateModel 仍引用 internal/NodeDelegateModel.hpp）
if(EXISTS "${QtNodes_DIR}/QtNodes")
    install(DIRECTORY "${QtNodes_DIR}/QtNodes/"
        DESTINATION include/QtNodes
        COMPONENT MergeLinkSDK
    )
endif()
if(EXISTS "${DEPENDS_DIR}/nodeeditor/MSVC/lib/QtNodes.lib")
    install(FILES "${DEPENDS_DIR}/nodeeditor/MSVC/lib/QtNodes.lib"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}
        COMPONENT MergeLinkSDK
    )
endif()
if(EXISTS "${DEPENDS_DIR}/nodeeditor/MSVC/bin/QtNodes.dll")
    install(FILES "${DEPENDS_DIR}/nodeeditor/MSVC/bin/QtNodes.dll"
        DESTINATION ${CMAKE_INSTALL_BINDIR}
        COMPONENT MergeLinkSDK
    )
endif()

# 【2026-11-12】旧 QtTimeLine 安装段已删；【2026-11-13】clip 基类随 BaseClass.dll 分发。

# 时间轴视图库（2026-11-13 迁 src/Common 并 DLL 化并入 SDK：第三方扩展
# 继承 BaseTimelineWidget/BaseTimeLineModel/BaseTrackDelegate 等自定义
# 时间轴 UI/交互，经 Flow::TimeLineBase 链接，头树随本段分发）
install(DIRECTORY "${CMAKE_SOURCE_DIR}/src/Common/TimeLineBase/"
    DESTINATION include/Common/TimeLineBase
    COMPONENT MergeLinkSDK
    FILES_MATCHING
        PATTERN "*.h"
        PATTERN "*.hpp"
        PATTERN "CMakeLists.txt" EXCLUDE
)

# ---------------------------------------------------------------------------
# CMake 包配置
# ---------------------------------------------------------------------------
install(EXPORT ${MERGELINK_SDK_EXPORT_NAME}
    FILE MergeLinkSDKTargets.cmake
    NAMESPACE Flow::
    DESTINATION ${MERGELINK_SDK_CMAKE_DIR}
    COMPONENT MergeLinkSDK
)

# ---------------------------------------------------------------------------
# 版本：与 Flow 产品版本一致（ConstantDefines.h → PRODUCT_VERSION）
# ---------------------------------------------------------------------------
set(MERGELINK_SDK_VERSION "${PROJECT_VERSION}")
set(MERGELINK_SDK_VERSION_MAJOR 0)
set(MERGELINK_SDK_VERSION_MINOR 0)
set(MERGELINK_SDK_VERSION_PATCH 0)
if(EXISTS "${CMAKE_SOURCE_DIR}/src/Common/AppConfig/ConstantDefines.h")
    file(STRINGS "${CMAKE_SOURCE_DIR}/src/Common/AppConfig/ConstantDefines.h" _ver_line
        REGEX "^#define PRODUCT_VERSION ")
    if(_ver_line)
        string(REGEX REPLACE "^#define PRODUCT_VERSION \"([^\"]+)\".*" "\\1" MERGELINK_SDK_VERSION "${_ver_line}")
    endif()
endif()
# 解析 major.minor.patch（多余段忽略）
if(MERGELINK_SDK_VERSION MATCHES "^([0-9]+)(\\.([0-9]+))?(\\.([0-9]+))?")
    set(MERGELINK_SDK_VERSION_MAJOR "${CMAKE_MATCH_1}")
    if(CMAKE_MATCH_3 STREQUAL "")
        set(MERGELINK_SDK_VERSION_MINOR 0)
    else()
        set(MERGELINK_SDK_VERSION_MINOR "${CMAKE_MATCH_3}")
    endif()
    if(CMAKE_MATCH_5 STREQUAL "")
        set(MERGELINK_SDK_VERSION_PATCH 0)
    else()
        set(MERGELINK_SDK_VERSION_PATCH "${CMAKE_MATCH_5}")
    endif()
endif()

configure_file(
    "${CMAKE_SOURCE_DIR}/cmake/MergeLinkSDKVersion.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDKVersion.h"
    @ONLY
)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDK_VERSION" "${MERGELINK_SDK_VERSION}\n")

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDKVersion.h"
    DESTINATION include/Flow
    COMPONENT MergeLinkSDK
)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDK_VERSION"
    DESTINATION .
    RENAME VERSION
    COMPONENT MergeLinkSDK
)

configure_package_config_file(
    "${CMAKE_SOURCE_DIR}/cmake/MergeLinkSDKConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDKConfig.cmake"
    INSTALL_DESTINATION ${MERGELINK_SDK_CMAKE_DIR}
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDKConfigVersion.cmake"
    VERSION "${MERGELINK_SDK_VERSION}"
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDKConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/MergeLinkSDKConfigVersion.cmake"
    DESTINATION ${MERGELINK_SDK_CMAKE_DIR}
    COMPONENT MergeLinkSDK
)

# 模板与文档
install(DIRECTORY "${CMAKE_SOURCE_DIR}/sdk/templates/"
    DESTINATION templates
    COMPONENT MergeLinkSDK
)
install(FILES "${CMAKE_SOURCE_DIR}/sdk/README.md"
    DESTINATION .
    COMPONENT MergeLinkSDK
)

# CLion / 命令行可构建的安装目标：默认安装到仓库 sdk/ 目录
set(_MERGELINK_SDK_DEFAULT_PREFIX "${CMAKE_SOURCE_DIR}/sdk")
if(NOT DEFINED CACHE{MERGELINK_SDK_PREFIX}
   OR MERGELINK_SDK_PREFIX STREQUAL "${CMAKE_BINARY_DIR}/MergeLinkSDK")
    set(MERGELINK_SDK_PREFIX "${_MERGELINK_SDK_DEFAULT_PREFIX}" CACHE PATH "MergeLinkSDK install prefix" FORCE)
endif()
add_custom_target(install-MergeLinkSDK
    COMMAND "${CMAKE_COMMAND}"
            --install "${CMAKE_BINARY_DIR}"
            --prefix "${MERGELINK_SDK_PREFIX}"
            --component MergeLinkSDK
    COMMENT "Installing MergeLinkSDK to ${MERGELINK_SDK_PREFIX}"
    VERBATIM
)
# 依赖核心库，避免未编译就安装
add_dependencies(install-MergeLinkSDK
    BaseClass
    DataTypes
    StatusContainer
    PropertyTreeWidget
    GUIElements
    AppConfig
    OSCTransmitter
    MediaManger
    TimestampGenerator
    TimeLineBase
)

message(STATUS "MergeLinkSDK install rules enabled (component MergeLinkSDK, version ${MERGELINK_SDK_VERSION})")
message(STATUS "  Build target: install-MergeLinkSDK -> ${MERGELINK_SDK_PREFIX}")
