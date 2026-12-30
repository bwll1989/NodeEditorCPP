cmake_minimum_required(VERSION 3.10)
# 标准程序
# 标准程序（CMake 目标名不含连字符；用户可见 exe 名经 OUTPUT_NAME 定为 MergeLink）
set(ProjectName "MergeLink")
# Headless 程序（产物 MergeLink Runtime.exe）
set(HeadlessProjectName ${ProjectName}Runtime)
# 产物名（资源管理器/任务栏/命令行可见）：MergeLink.exe 与 MergeLink Runtime.exe
set(PRODUCT_EXE_NAME "MergeLink")
set(HEADLESS_EXE_NAME "MergeLinkRuntime")
project(${ProjectName} VERSION 1.1 LANGUAGES CXX)
# set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
# 产品版本号见 src/Common/AppConfig/ConstantDefines.h（PRODUCT_VERSION）
# 设置所有目标的默认输出目录
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# 设置插件的输出目录
set(PLUGIN_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/plugins/DataFlow")
# 媒体片段（时间轴 clip）插件输出目录（2026-11-13 用户定案：bin/plugins/TimeLine，
# 对齐 DataFlow 先例——节点插件=plugins/DataFlow、片段插件=plugins/TimeLine）
set(TIMELINE_PLUGIN_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/plugins/TimeLine")

# 确保插件目录存在
file(MAKE_DIRECTORY ${PLUGIN_OUTPUT_DIRECTORY})
file(MAKE_DIRECTORY ${TIMELINE_PLUGIN_OUTPUT_DIRECTORY})

set(CMAKE_INSTALL_PREFIX "${CMAKE_BINARY_DIR}/install")
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
enable_language(C)
set(DEPENDS_DIR "${CMAKE_SOURCE_DIR}/3rdParty")
set(CMAKE_PREFIX_PATH ${DEPENDS_DIR})
# 授权 SDK 运行库权威源（2026-12-24 上移到全局：原定义在文件尾段，晚于
# add_subdirectory(tools/MediaDisplay)——display 的 POST_BUILD 部署清单
# 引用时变量尚为空，licensingclient.dll 静默缺位）
set(LicenseSDK_RUNTIME_DLL "${DEPENDS_DIR}/license-sdk-ff134bf9f66a/native/lib/win-x64/licensingclient.dll")

# hwinfo v2（2026-12-15）：预编译静态库安装于 3rdParty/hwinfo/install，
# 供 SysInfoViewer 独立工具的 HwinfoSystemSampler 桥接层（C++23 TU）使用
list(APPEND CMAKE_PREFIX_PATH "${DEPENDS_DIR}/hwinfo/install")
find_package(lfreist-hwinfo CONFIG REQUIRED)

INCLUDE_DIRECTORIES(${CMAKE_SOURCE_DIR}/src)
INCLUDE_DIRECTORIES(${CMAKE_SOURCE_DIR}/src/Common/Gui)
INCLUDE_DIRECTORIES(${CMAKE_SOURCE_DIR}/src/Common/Devices)
#INCLUDE_DIRECTORIES(${CMAKE_SOURCE_DIR}/src/DataTypes)
# 【2026-11-12】src/Clips 全局 include 已删（旧帧基 clip 插件目录退役，实现迁 src/Clips）
add_definitions(-DQT_MESSAGELOGCONTEXT)
# 【2026-11-20】压制 getenv C4996：全项目 39 处调用均为进程启动时读一次的
# 诊断开关/环境配置（MS_CANVAS_DBG 等），零竞态风险；_dupenv_s 会给诊断
# 代码引入 free 管理噪音，全局压制是对应此用例的标准做法（CRT 专属定义，
# 不影响非 MSVC 构建）
add_definitions(-D_CRT_SECURE_NO_WARNINGS)

# 设置Qt MSVC版本的路径
set(CMAKE_PREFIX_PATH "C:/Qt/6.5.3/msvc2019_64") # 请根据实际安装路径修改此处
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL") # 或 MultiThreaded
# 设置编译选项
add_compile_options("/permissive-")
add_compile_options("/Zc:__cplusplus")
add_compile_options("/utf-8")
# 设置Spdlog库
set(Spdlog_INCLUDE_DIRS "${DEPENDS_DIR}/spdlog/include" )
set(Spdlog_LIBRARIES "${DEPENDS_DIR}/spdlog/MSVC/lib/spdlog.lib")
INCLUDE_DIRECTORIES(${Spdlog_INCLUDE_DIRS})
message("--Found spdlog ${Spdlog_LIBRARIES}")

# 设置QtNodes库
set(QtNodes_DIR "${DEPENDS_DIR}/nodeeditor/install/include")
set(QtNodes_LIBRARIES "${DEPENDS_DIR}/nodeeditor/install/lib/QtNodes.lib")
INCLUDE_DIRECTORIES(${QtNodes_DIR})
message("-- Found QtNodes ${QtNodes_DIR}")
# 函数级注释：提供可导出的 IMPORTED 目标，供 BaseClass/DataTypes 与 MergeLinkSDK 使用
if(NOT TARGET QtNodes::QtNodes)
    add_library(QtNodes::QtNodes SHARED IMPORTED GLOBAL)
    set_target_properties(QtNodes::QtNodes PROPERTIES
        IMPORTED_IMPLIB "${QtNodes_LIBRARIES}"
        IMPORTED_LOCATION "${DEPENDS_DIR}/nodeeditor/MSVC/bin/QtNodes.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${QtNodes_DIR}"
        INTERFACE_COMPILE_DEFINITIONS "NODE_EDITOR_SHARED"
    )
endif()


# 设置ADS库
# ADS 5.x 起 ads_version.h 由 CMake 生成并安装到 MSVC/include/...，
set(ADS_INCLUDE_DIRS
    "${DEPENDS_DIR}/Qt-Advanced-Docking-System/MSVC/include/qtadvanceddocking-qt6"
)
set(ADS_LIBRARIES "${DEPENDS_DIR}/Qt-Advanced-Docking-System/MSVC/lib/qtadvanceddocking-qt6.lib")
INCLUDE_DIRECTORIES(${ADS_INCLUDE_DIRS})
message("-- Found qt6advanceddocking ${ADS_INCLUDE_DIRS}")

# 设置 QWindowKit 库（无边框窗口）
set(QWINDOWKIT_INSTALL_DIR "${DEPENDS_DIR}/qwindowkit/install")
set(QWindowKit_DIR "${QWINDOWKIT_INSTALL_DIR}/lib/cmake/QWindowKit")
find_package(QWindowKit COMPONENTS Core Widgets REQUIRED)
message(STATUS "Found QWindowKit ${QWINDOWKIT_INSTALL_DIR}")

# 设置portaudio库
set(portaudio_DIR "${DEPENDS_DIR}/portaudio/include")
set(portaudio_LIBRARIES "${DEPENDS_DIR}/portaudio/build/MSVC/lib/portaudio.lib")
INCLUDE_DIRECTORIES(${portaudio_DIR})
message("-- Found portaudio ${portaudio_DIR}")

# 设置libltc库
set(Libltc_DIR "${DEPENDS_DIR}/libltc_cmake")
set(Libltc_LIBRARIES "${Libltc_DIR}/MSVC/lib/libltc.lib")
INCLUDE_DIRECTORIES("${DEPENDS_DIR}/libltc_cmake/src")
message("-- Found libltc ${DEPENDS_DIR}/libltc_cmake/src")

# 设置RtMidi库（静态编译，WinMM 后端，供 MTC Receiver/Sender/GeneratorNode 使用）
set(RtMidi_DIR "${DEPENDS_DIR}/rtmidi")
add_library(rtmidi STATIC "${RtMidi_DIR}/RtMidi.cpp")
# RtMidi 6.1 不再自动检测平台后端，必须显式启用 WinMM 后端，否则枚举/收发全部抛"no API support"
target_compile_definitions(rtmidi PRIVATE RTMIDI_API_WINMM)
# 关闭"设备名追加端口号"的防重名机制，保持与系统/Reaper 显示一致（本项目 UI 自带 index 前缀区分）
target_compile_definitions(rtmidi PRIVATE RTMIDI_DO_NOT_ENSURE_UNIQUE_PORTNAMES)
target_include_directories(rtmidi PUBLIC "${RtMidi_DIR}")
target_link_libraries(rtmidi PUBLIC winmm)
target_compile_definitions(rtmidi PRIVATE -DNODE_EDITOR_SHARED)
message("-- Found RtMidi ${RtMidi_DIR}")

# 设置tinyosc库
set(tinyosc_DIR "${DEPENDS_DIR}/tinyosc-msvc")
include_directories(${tinyosc_DIR})
message("-- Found tinyosc ${tinyosc_DIR}")

# FFmpeg：主工程仅配置路径变量与头文件搜索路径，不在 Flow/Runtime 上 link；插件/Clip 自行 target_link_libraries
#set(FFMPEG_ROOT "${DEPENDS_DIR}/ffmpeg-n7.1-184-gdc07f98934-win64-gpl-shared-7.1")
set(FFMPEG_ROOT "${DEPENDS_DIR}/ffmpeg-8.1.1-full_build-shared")
set(FFMPEG_INCLUDE_DIRS "${FFMPEG_ROOT}/include")
set(FFMPEG_LIB_DIRS "${FFMPEG_ROOT}/lib")
include_directories(${FFMPEG_INCLUDE_DIRS})
message("-- Found FFmpeg : ${FFMPEG_INCLUDE_DIRS}")


# 设置Eigen3库
set(Eigen3_DIR "${DEPENDS_DIR}/eigen-3.4.0/INSTALL/share/eigen3/cmake")
find_package(Eigen3 REQUIRED)
INCLUDE_DIRECTORIES(${EIGEN3_INCLUDE_DIR})
message("-- Found Eigen3 ${EIGEN3_INCLUDE_DIR}")


# 设置OpenCV库
set(OpenCV_DIR "${DEPENDS_DIR}/opencv/build")
#set(OpenCV_LIBRARIES "${DEPENDS_DIR}/opencv/build/x64/vc16/lib")
find_package(OpenCV REQUIRED)	# 找到opencv库
include_directories(${OpenCV_INCLUDE_DIRS})
message("-- Found OpenCV ${OpenCV_DIR}")

# 设置QtColorWidgets库
set(QtColorWidgets_DIR "${DEPENDS_DIR}/Qt-Color-Widgets")
set(QtColorWidgets_LIBRARIES "${QtColorWidgets_DIR}/install/lib/QtColorWidgets.lib")
INCLUDE_DIRECTORIES("${QtColorWidgets_DIR}/install/include")

#设置Poco库
set(Poco_DIR "${DEPENDS_DIR}/poco-1.15.3-all/install/cmake")
find_package(Poco CONFIG REQUIRED Foundation Util Net JSON)
include_directories(${Poco_INCLUDE_DIRS})
message("-- Found Poco ${Poco_DIR}")
# QMQTT path
set(QMQTT_INSTALL_DIR "${DEPENDS_DIR}/qmqtt/install")
include_directories("${QMQTT_INSTALL_DIR}/include")
link_directories("${QMQTT_INSTALL_DIR}/lib")
# NDI 6 SDK
add_library(ms_ndi SHARED IMPORTED)
set_target_properties(ms_ndi PROPERTIES
        IMPORTED_LOCATION   "${DEPENDS_DIR}/NDI 6 SDK/Bin/x64/Processing.NDI.Lib.x64.dll"
        IMPORTED_IMPLIB     "${DEPENDS_DIR}/NDI 6 SDK/Lib/x64/Processing.NDI.Lib.x64.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${DEPENDS_DIR}/NDI 6 SDK/Include")
# Spout2 SDK 包装静态库（2026-11-13 更名 SpoutBase，与 BaseClass/TimeLineBase
# 命名逻辑统一；帕斯卡 + Base 后缀，勿再用 ms_ 前缀）
add_library(SpoutBase STATIC
        "${DEPENDS_DIR}/Spout2-2.007.017/SPOUTSDK/SpoutGL/SpoutDirectX.cpp"
        "${DEPENDS_DIR}/Spout2-2.007.017/SPOUTSDK/SpoutGL/SpoutSenderNames.cpp"
        "${DEPENDS_DIR}/Spout2-2.007.017/SPOUTSDK/SpoutGL/SpoutSharedMemory.cpp"
        "${DEPENDS_DIR}/Spout2-2.007.017/SPOUTSDK/SpoutGL/SpoutFrameCount.cpp"
        "${DEPENDS_DIR}/Spout2-2.007.017/SPOUTSDK/SpoutGL/SpoutUtils.cpp")
target_include_directories(SpoutBase PUBLIC
        "${DEPENDS_DIR}/Spout2-2.007.017/SPOUTSDK/SpoutGL")
target_link_libraries(SpoutBase PUBLIC d3d11 dxgi)
target_compile_options(SpoutBase PRIVATE /w)

## 设置Qtpropertybrowser库
set(Qtpropertybrowser_LIBRARIES "${DEPENDS_DIR}/qtpropertybrowser/lib/Qt6PropertyBrowser.lib")
include_directories("${DEPENDS_DIR}/qtpropertybrowser/src")
message("-- Found Qtpropertybrowser ${Qtpropertybrowser_DIR}")

# 设置QT库
# 【2026-11-26 清理】Multimedia/MultimediaWidgets/Graphs 全工程零链接已移除
# （CaptureNode/ROINode 插件的 Qt6::Multimedia 死链已同步删除；QML 侧 QtGraphs
#  由 DataVisualNode 的 qml import 运行时加载，不依赖 C++ find_package）
# 【2026-11-26 QML→QWidget 迁移】DataBrowser 改纯 QWidget（QTreeView）实现，
# Quick/QuickWidgets/QuickControls2/QmlWorkerScript 全工程移除；
# Qml 组件保留——SendScheduler/OscListWidget/多个脚本节点用 QJSEngine（Qt6Qml.dll）
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Core Gui Widgets Concurrent OpenGL OpenGLWidgets WebSockets)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Core Gui Widgets Network Concurrent Qml
        OpenGL OpenGLWidgets WebSockets SerialPort Svg)
# ============ 子项目引入总表（顺序保持原样，仅补分组注释） ============
# ---- Clips：媒体 Clip 插件（磁盘 .plugin 形态，纯磁盘驱动无兜底；
#      输出=bin/plugins/TimeLine/，WorkScenePluginLoader 按 exe 相对目录扫描） ----
# 添加Clips模块
add_subdirectory(src/Clips)
# ---- Nodes：数据流节点插件（foreach 驱动 ALL_NODES 单一清单） ----
# ---- CefBox：CEF OSR 运行时底座（Qt-free；Web Render 节点重构 P0，
#      必须先于 src/Nodes 引入——WebRender 插件将链接它） ----
add_subdirectory(src/Common/CefBox)
# 添加Nodes模块
add_subdirectory(src/Nodes)
add_subdirectory(src/Common/Devices/OSCSender)
add_subdirectory(src/Common/Devices/MqttClient)
# FTDAWController 已退役（DAWControllerNode 2026-12-09 改纯 HTTP 2004，见 Doc.md）
#add_subdirectory(src/Common/Devices/FTDAWController)
add_subdirectory(src/Common/Devices/NDVController)
add_subdirectory(src/Common/Devices/SpoutReceiver)
add_subdirectory(src/Common/GUI/OscListWidget)
add_subdirectory(src/Common/GUI/Elements)
add_subdirectory(src/Common/Devices/ArtnetSender)
add_subdirectory(src/Common/Devices/TimestampGenerator)
add_subdirectory(src/Common/Devices/MediaLibrary)
#add_subdirectory(src/Common/Devices/ModelDataBridge)
add_subdirectory(src/Common/Devices/GraphSnapshotBridge)
#add_subdirectory(src/Common/GUI/DelayListWidget)
add_subdirectory(src/Nodes/BuildInNodes)   # 内置节点插件（与 src/Nodes 的 ALL_NODES 清单并列、独立引入）
#add_subdirectory(src/Common/GUI/DockHub)
add_subdirectory(src/Common/DataTypes)

# MTC 设备库子项目
add_subdirectory(src/Common/Devices/MtcDevices)
add_subdirectory(src/Common/Devices/StatusContainer)
add_subdirectory(src/Common/AppConfig)
# ---- TUIO 1.1 官方参考实现（LGPL-3.0，编为 Tuio11.dll 动态链接；
#      供 TuioInNode 插件使用，server 侧已启用、SDL demo 已剔除） ----
# 上游源码不入库（.gitignore /3rdParty），需手动克隆：
#   git clone https://github.com/mkalten/TUIO11_CPP 3rdParty/TUIO11_CPP
# （本仓只在 3rdParty/TUIO11_CPP/ 内维护 CMakeLists.txt 与 TUIOMsvcPrelude.h 两个自写文件，已入库）
add_subdirectory(3rdParty/TUIO11_CPP)
# ---- tools：独立工具子项目（与主程序解耦，各自自洽） ----
# 手势动作库录制工具（独立 exe，与 Flow 共用 bin 目录下的 MediaPipe 模型）
add_subdirectory(tools/GestureRecorder)
# Artnet 录制工具（独立 exe，Qt Widgets + FFmpeg）
add_subdirectory(tools/ArtnetRecorder)
add_subdirectory(tools/SequenceToFap)
add_subdirectory(src/Common/GUI/PropertyTreeWidget)
add_subdirectory(src/Common/BaseClass)
# TimeLineBase：时间轴视图 DLL（原 ms_qttimeline，2026-11-13 更名与 BaseClass
# 命名逻辑统一；迁 src/Common 并由静态库升级 SHARED，BaseClass.dll 同款导出
# 模式；Flow 特有适配层 QtTimelineModelAdapter 等仍留 src/Widget/Timeline
# （时间轴桥）直接编进主程序源列表——通用片段 UI 已迁 Common/ClipPanelBase、
# 片段专属编辑区随片段插件走，2026-11-13 片段插件化）
add_subdirectory(src/Common/TimeLineBase)
# HAP DXT 直传（2026-11-17 阶段1）：hap_codec（Vidvox HapCodecSDK + snappy
# vendored 直编）共享静态库——【必须先于 MediaCore】挂载，其
# target_link_libraries(hap_codec) 引用该目标（晚于定义挂载会被当字面库名）
add_subdirectory(3rdparty/hap)
add_subdirectory(src/Common/MediaCore)
# ClipPanelBase：通用片段 UI 框架 DLL（2026-11-13 片段插件化——片段属性
# 面板 + Tween 合并区自主程序迁入；依赖 MediaCore/MediaManger/GUIElements/
# BaseClass，必须在四者之后）
add_subdirectory(src/Common/ClipPanelBase)
# MergePlayer：显示端独立程序（原 FlowDisplay，品牌 2026-12-11）
add_subdirectory(tools/MediaDisplay)
# SysInfoViewer：系统信息独立工具（hwinfo 后端隔离运行，主程序 QProcess 调起；2026-12-15）
add_subdirectory(tools/SysInfoViewer)

set(CALC_SOURCE_FILES
        main.cpp
        3rdParty/tinyosc-msvc/tinyosc.c
        3rdParty/tinyosc-msvc/tinyosc.h
        res/resources.qrc
        src/Widget/NodeWidget/CustomGraphicsView.cpp
        src/Widget/NodeWidget/CustomGraphicsView.h
        src/Widget/PluginsMangerWidget/PluginsManagerWidget.cpp
        src/Widget/PluginsMangerWidget/PluginsManagerWidget.hpp
        src/Widget/NodeWidget/CustomDataFlowGraphModel.h
        src/Widget/NodeWidget/CustomDataFlowGraphModel.cpp
        src/Widget/NodeWidget/CustomFlowGraphicsScene.cpp
        src/Widget/NodeWidget/CustomFlowGraphicsScene.h
        src/Widget/NodeWidget/NodeCreateSceneMenu.cpp
        src/Widget/NodeWidget/NodeCreateSceneMenu.hpp
        src/Widget/NodeWidget/DataflowViewsManger.hpp
        src/Widget/NodeWidget/DataflowViewsManger.cpp
        src/Widget/PortEditWidget/PortEditAddRemoveWidget.hpp
        src/Widget/PortEditWidget/PortEditAddRemoveWidget.cpp
        src/Widget/MenuBarWidget/AboutWidget.hpp
        src/Widget/MainWindow/MainWindow.hpp
        src/Widget/MainWindow/MainWindow.cpp
        src/Widget/MainWindow/FramelessConfirmDialog.hpp
        src/Widget/MainWindow/FramelessConfirmDialog.cpp
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbar.cpp
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbar.h
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbar_p.h
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbutton.cpp
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbutton.h
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbutton_p.h
        src/Widget/MainWindow/MainWindowHeadLess.cpp
        src/Widget/MainWindow/MainWindowHeadLess.hpp
        src/Widget/MainWindow/ProjectSnapshotBuilder.hpp
        src/Widget/MainWindow/ProjectSnapshotBuilder.cpp
        src/Widget/SplashWidget/CustomSplashScreen.cpp
        src/Widget/SplashWidget/CustomSplashScreen.hpp
        src/Widget/ExternalControl/ExternalControler.cpp
        src/Widget/ExternalControl/ExternalControler.hpp
        src/Widget/ConsoleWidget/LogWidget.hpp
        src/Widget/ConsoleWidget/LogWidget.cpp
        src/Widget/ConsoleWidget/LogHandler.cpp
        src/Widget/ConsoleWidget/LogHandler.hpp
        src/Common/Log/LogRingBuffer.hpp
        src/Common/Log/LogRingBuffer.cpp
        src/Widget/MenuBarWidget/MenuBarWidget.cpp
        src/Widget/MenuBarWidget/MenuBarWidget.h
        src/Widget/MenuBarWidget/SettingWidget.cpp
        src/Widget/MenuBarWidget/SettingWidget.h

#        src/Widget/PropertyWidget/PropertyWidget.cpp
#        src/Widget/PropertyWidget/PropertyWidget.hpp
        src/Widget/NodeLibraryWidget/draggabletreewidget.cpp
        src/Widget/NodeLibraryWidget/draggabletreewidget.hpp
#        src/Widget/NodeLibraryWidget/NodeLibraryWidget.cpp
#        src/Widget/NodeLibraryWidget/NodeLibraryWidget.h
#        src/Widget/NodeListWidget/NodeListWidget.cpp
#        src/Widget/NodeListWidget/NodeListWidget.hpp
        src/Common/Devices/TcpServer/TcpServer.cpp
        src/Common/Devices/TcpServer/TcpServer.h
        src/Common/Devices/TcpClient/TcpClient.cpp
        src/Common/Devices/TcpClient/TcpClient.h
        src/Common/Devices/TcpClient/TcpClientWorker.h
        src/Common/Devices/TcpClient/TcpClientWorker.cpp
        src/Common/Devices/UdpSocket/UdpSocket.cpp
        src/Common/Devices/UdpSocket/UdpSocket.h
        src/Common/Devices/SerialPort/SerialPort.cpp
        src/Common/Devices/SerialPort/SerialPort.h
        src/Common/Devices/SerialPort/SerialPortWorker.cpp
        src/Common/Devices/SerialPort/SerialPortWorker.h
        src/Common/Devices/WebSocketServer/WebSocketServer.cpp
        src/Common/Devices/WebSocketServer/WebSocketServer.h
        src/Common/Devices/WebSocketClient/WebSocketClient.cpp
        src/Common/Devices/WebSocketClient/WebSocketClient.h
        src/Common/Devices/WebSocketClient/WebSocketClientWorker.h
        src/Common/Devices/WebSocketClient/WebSocketClientWorker.cpp
        src/Common/Devices/OSCReceiver/OSCReceiver.cpp
        src/Common/Devices/OSCReceiver/OSCReceiver.h
        src/Common/Devices/LTCDecoder/LTCDecoder.cpp
        src/Common/Devices/LTCDecoder/LTCDecoder.h
        src/Common/Devices/LtcReceiver/LtcReceiver.cpp
        src/Common/Devices/LtcReceiver/LtcReceiver.h
        src/Common/Devices/JSEngineDefines/JSEngineDefines.hpp
        src/Common/Devices/JSEngineDefines/SupportWidgets.hpp
        src/Common/GUI/DataTreeModel/DataTreeModel.h
        src/Common/GUI/DataTreeModel/DataTreeModel.cpp
        src/Common/GUI/DataTreeModel/DataBrowserWidget.h
        src/Common/GUI/DataTreeModel/DataBrowserWidget.cpp
        src/Widget/CalendarWidget/CalendarWidget.cpp
        src/Widget/CalendarWidget/CalendarWidget.hpp
        src/Widget/CalendarWidget/ScheduledTaskWidget.cpp
        src/Widget/CalendarWidget/ScheduledTaskWidget.hpp
        src/Widget/CalendarWidget/ScheduledTaskModel.cpp
        src/Widget/CalendarWidget/ScheduledTaskModel.hpp
        src/Widget/CalendarWidget/TaskItemWidget.cpp
        src/Widget/CalendarWidget/TaskItemWidget.hpp
        src/Widget/CalendarWidget/TaskEditPopup.cpp
        src/Widget/CalendarWidget/TaskEditPopup.hpp
        src/Widget/CalendarWidget/ScheduledTaskManager.cpp
        src/Widget/CalendarWidget/ScheduledTaskManager.hpp
        src/Widget/MediaLibraryWidget/MediaLibraryWidget.cpp
        src/Widget/MediaLibraryWidget/MediaLibraryWidget.h
        src/Widget/MediaLibraryWidget/HapImportChoiceDialog.cpp
        src/Widget/MediaLibraryWidget/HapImportChoiceDialog.h
        src/Widget/ExternalControl/HttpServer.cpp
        src/Widget/ExternalControl/HttpServer.hpp
        # REST v1 独立服务（graph/tasks 自 HttpServer 迁出）：GUI 按需装配，
        # Runtime 不装配（/api/v1/* 恒 404）；Settings 开关 Network/RestApiEnabled
        src/Widget/ExternalControl/RestApiService.cpp
        src/Widget/ExternalControl/RestApiService.hpp
        src/Widget/ExternalControl/ActionRegistry.cpp
        src/Widget/ExternalControl/ActionRegistry.h
        src/Widget/ExternalControl/ExportActionDialog.cpp
        src/Widget/ExternalControl/ExportActionDialog.h
        src/Widget/TimeLineWidget/QtTimelineModelAdapter.cpp
        # 时敏指令发送调度线程（2026-11-22 治本）：Mapping/Artnet 逐帧发送
        # 独立线程（时钟 deadline 醒 + 快照交接 + FFmpeg DMX 解码）——
        # Headless 同编（CALC_SOURCE_FILES），两目标都需补链 FFmpeg/ArtnetService
        src/Widget/TimeLineWidget/SendScheduler.cpp
        src/Widget/TimeLineWidget/SendScheduler.hpp
        # 【2026-11-13 片段插件化】通用片段 UI 迁 Common/ClipPanelBase.dll、
        # 片段专属编辑区随片段插件走（src/Clips/Text|Live/，编进 .plugin）
        # ——主程序不再含任何片段 UI 源码，改片段 UI 只重编对应插件。
        # 下发运行时桥（EditorRuntime/ClockProvider PIMPL——运行时头 include
        # 链拖 Poco/protobuf 重头图，主窗口 TU 经桥隔离，细节一律桥内编译）
        src/Widget/TimeLineWidget/MsRuntimeBridge.cpp
        src/Widget/TimeLineWidget/MsRuntimeBridge.hpp
        # timeline 音频 bus 宿主：runtime 混音 → 注册表环形队列 →
        # TimeLineAudioBus 节点（include MediaCore audio 头——重头图
        # 集中本 TU，消费方只见面头）
        src/Widget/TimeLineWidget/TimelineAudioBusHost.cpp
        src/Widget/TimeLineWidget/TimelineAudioBusHost.hpp
        # 时间轴播放总控（2026-11-16 自 MainWindow 提取）：工具栏三动作 +
        # 33ms tick 播放头回显 + OSC 地址树绑定/出站反馈状态机（依赖注入）
        src/Widget/TimeLineWidget/TimelinePlaybackController.cpp
        src/Widget/TimeLineWidget/TimelinePlaybackController.hpp
        # 外部时钟跟随器（2026-12-08 Sync 跟随链）：LTC/MTC → SyncData →
        # 节点 SYNC 入口 → Registry 外部源 → Chase 转译驱动时间轴走带
        src/Widget/TimeLineWidget/TimelineSyncFollower.cpp
        src/Widget/TimeLineWidget/TimelineSyncFollower.hpp
        # PreviewCanvas：预览画布 + 渲染器 + 屏幕 warp + 屏幕属性对话框
        src/Widget/PreviewCanvasWidget/SceneCanvasWidget.cpp
        src/Widget/PreviewCanvasWidget/PreviewRenderer.cpp
        src/Widget/PreviewCanvasWidget/ScreenWarpPanel.cpp
        src/Widget/PreviewCanvasWidget/ScreenPropertyDialog.cpp
        # 3D 视口贴图层（阶段1 GL 化：HAP DXT 压缩直传 + 单应透视校正；
        # 复用 tools/MediaDisplay 的 GlLoader 函数表——零新依赖）
        src/Widget/PreviewCanvasWidget/Canvas3DGl.cpp

        # GL 直通预览（复用 display 端 GL 合成后端；CUDA 缺失走桩回退）
        # 2026-11-12 display 已迁至 tools/MediaDisplay 子项目
        src/Widget/TimeLineWidget/QtTimelineModelAdapter.hpp
        src/Widget/PreviewCanvasWidget/SceneCanvasWidget.hpp
        src/Widget/PreviewCanvasWidget/PreviewRenderer.hpp
        src/Widget/PreviewCanvasWidget/Canvas3DGl.hpp
        # 【2026-11-13 彻底解耦】主程序源列表不含任何片段插件头——
        # 类型表完全由磁盘 plugin/*.plugin 驱动（QPluginLoader 运行时加载），
        # 没有对应 .plugin 文件 = 该片段类型不存在，Add Track 菜单不露项。
        # GL 直通后端实现（Flow 侧定义 MS_GL_NO_CUDA 走恒失败桩，
        # 不编 GlCudaInterop.cpp——CUDA 互操作仅 display 端启用）
        tools/MediaDisplay/GlRenderer.cpp
        tools/MediaDisplay/GlContextWGL.cpp
        tools/MediaDisplay/GlLoader.cpp
)

# 函数级注释：定义 Headless 版本源文件（用 headless_main.cpp 替换 main.cpp）
set(HEADLESS_SOURCE_FILES ${CALC_SOURCE_FILES})
list(REMOVE_ITEM HEADLESS_SOURCE_FILES main.cpp)
# MergeLink Runtime 使用 MainWindowHeadLess，无需 GUI 主窗口与 QWindowKit 标题栏源码
# 【2026-11-23】TimelinePlaybackController 不再剔除——headless 时间轴回放
# （MergeLink Runtime 加载含 mediaTimeline 的 .flow 后自动下发+驱动 display 播放）
# 复用 GUI 同一播放总控（preview_/audioBus_/timeline_ Deps 允许 null）
list(REMOVE_ITEM HEADLESS_SOURCE_FILES
        src/Widget/MainWindow/MainWindow.cpp
        src/Widget/MainWindow/MainWindow.hpp
        src/Widget/MainWindow/FramelessConfirmDialog.cpp
        src/Widget/MainWindow/FramelessConfirmDialog.hpp
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbar.cpp
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbar.h
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbar_p.h
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbutton.cpp
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbutton.h
        3rdParty/qwindowkit/examples/shared/widgetframe/windowbutton_p.h)
list(APPEND HEADLESS_SOURCE_FILES headless_main.cpp)

if(${QT_VERSION_MAJOR} GREATER_EQUAL 6)
    qt_add_executable(${ProjectName}
            MANUAL_FINALIZATION
            ${CALC_SOURCE_FILES}
            res/res.rc
    )
    # 函数级注释：Qt6 下添加 Headless 可执行目标
    qt_add_executable(${HeadlessProjectName}
            MANUAL_FINALIZATION
            ${HEADLESS_SOURCE_FILES}
            res/headless.rc
    )
else()
    if(ANDROID)
        add_library(${ProjectName} SHARED
                ${CALC_SOURCE_FILES}
        )
    else()
        add_executable(${ProjectName}
                ${CALC_SOURCE_FILES}
                res/res.rc
        )
        # 函数级注释：Qt5/非 Android 下添加 Headless 可执行目标
        add_executable(${HeadlessProjectName}
                ${HEADLESS_SOURCE_FILES}
                res/headless.rc
        )
    endif()
endif()

# 【2026-12-14 License SDK 迁移 ff134bf9f66a】内置授权页版 SDK；licensingclient.dll 随构建
# 拷到 GUI/Headless exe 同目录（LicenseClientSdk 按"应用程序目录 → 搜索路径"加载，
# 此前该变量悬空、DLL 依赖部署脚本手工摆放）。变量定义已上移到文件头
# （DEPENDS_DIR 旁）——display 部署清单在 add_subdirectory 内也要用。
if(WIN32 AND EXISTS "${LicenseSDK_RUNTIME_DLL}")
    foreach(_license_target ${ProjectName} ${HeadlessProjectName})
        if(TARGET ${_license_target})
            add_custom_command(TARGET ${_license_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${LicenseSDK_RUNTIME_DLL}"
                    $<TARGET_FILE_DIR:${_license_target}>)
        endif()
    endforeach()
endif()
target_compile_definitions(${ProjectName} PRIVATE -DNODE_EDITOR_SHARED)
# GL 直通预览走恒失败桩（CUDA 互操作仅 display 端启用；GlRenderer.cpp 内部按此宏裁剪）
target_compile_definitions(${ProjectName} PRIVATE MS_GL_NO_CUDA)
target_compile_definitions(${ProjectName} PRIVATE CLIENTCONTROLLER_LIBRARY)
target_compile_definitions(${ProjectName} PRIVATE OSCLISTWIDGET_LIBRARY)
#target_compile_definitions(${ProjectName} PRIVATE OSCTRANSMITTER_LIBRARY)
# 设置QWindowKit的示例共享文件路径
target_include_directories(${ProjectName} PRIVATE
        "${DEPENDS_DIR}/qwindowkit/examples/shared"
        # 【2026-11-13 CMake 重整补链】主程序源直接引用的两处头目录
        #（替代旧全局 INCLUDE_DIRECTORIES(src/Clips)，头路径不外泄给其他 target；
        #  彻底解耦后主程序不再 include 任何片段插件头，src/Clips 无需任何条目）：
        "${CMAKE_SOURCE_DIR}/src/Widget/PreviewCanvasWidget"   # SceneCanvasWidget.hpp（MainWindow 裸名 include）
        "${CMAKE_SOURCE_DIR}/tools/MediaDisplay"         # GlRenderer.hpp（GL 直通预览复用 display 合成后端）
)
target_link_libraries(${ProjectName}
        PUBLIC
            Qt${QT_VERSION_MAJOR}::Widgets
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Qml
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::OpenGL
            Qt${QT_VERSION_MAJOR}::OpenGLWidgets
            Qt${QT_VERSION_MAJOR}::WebSockets
            Qt${QT_VERSION_MAJOR}::Svg
            ${portaudio_LIBRARIES}
            ${QtNodes_LIBRARIES}
            ${Spdlog_LIBRARIES}
            ${ADS_LIBRARIES}
            ${Libltc_LIBRARIES}
            ${OpenCV_LIBRARIES}
            Poco::Foundation
            Poco::Net
            GUIElements
            Opengl32
            OSCTransmitter
            DataTypes
            BuildInNodes       # STATIC：PluginsManagerWidget 内置节点清单真实引用（2026-11-26 核查保留）
            TimestampGenerator
            MediaManger
#            ModelDataBridge
            GraphSnapshotBridge
#            DelayListWidget
#            DockHub
            StatusContainer
            AppConfig
            BaseClass       # 节点委托 + 片段基类层（SceneClipModel/TimeLineStyle 符号源）
            MqttClient
            QWindowKit::Widgets
            MediaCore
            TimeLineBase    # 时间轴视图 DLL（PUBLIC NODE_TIMELINE_SHARED 随链接传播=dllimport，缺宏 TimelineExports.hpp 直接 #error）
            ClipPanelBase   # 通用片段 UI 框架 DLL（片段属性面板 + Tween 合并区；2026-11-13 片段插件化）
            ArtnetService   # 发送调度线程：DMX 状态表写入/50Hz 泵（SendScheduler 2026-11-22）
)
# 发送调度线程的 FFmpeg 解码（DMX 视频逐帧）——全路径 .lib，对齐
# plugin_artnet 同款（SendScheduler 2026-11-22）
target_link_libraries(${ProjectName} PRIVATE
        "${FFMPEG_LIB_DIRS}/avformat.lib"
        "${FFMPEG_LIB_DIRS}/avcodec.lib"
        "${FFMPEG_LIB_DIRS}/avutil.lib")
# MediaCore 依赖的 protobuf/abseil 运行时 DLL 随主程序分发（prebuilt DLL 模式必需）
mc_copy_runtime_dlls(${ProjectName} "${DEPENDS_DIR}/protobuf-35.1/install_msvc_prebuilt")

# 为 Headless 目标定义编译宏（与主程序一致）
target_compile_definitions(${HeadlessProjectName} PRIVATE -DNODE_EDITOR_SHARED)
# 与 Flow 一致：GL 直通桩模式（不编 CUDA 互操作）
target_compile_definitions(${HeadlessProjectName} PRIVATE MS_GL_NO_CUDA)
# 与 Flow 一致的头目录（Headless 源列表同样含 QtTimelineModelAdapter/SceneCanvasWidget；
# src/Clips 条目 2026-11-13 片段插件化后删除——插件头经全局 src 根解析）
target_include_directories(${HeadlessProjectName} PRIVATE
        "${CMAKE_SOURCE_DIR}/src/Widget/PreviewCanvasWidget"
        "${CMAKE_SOURCE_DIR}/tools/MediaDisplay"
)
target_compile_definitions(${HeadlessProjectName} PRIVATE CLIENTCONTROLLER_LIBRARY)
target_compile_definitions(${HeadlessProjectName} PRIVATE OSCLISTWIDGET_LIBRARY)
# 为 Headless 目标链接与主程序一致的库（不含 FFmpeg，FFmpeg 由插件按需链接）
target_link_libraries(${HeadlessProjectName}
        PUBLIC
            Qt${QT_VERSION_MAJOR}::Widgets
            Qt${QT_VERSION_MAJOR}::Gui
            Qt${QT_VERSION_MAJOR}::Core
            Qt${QT_VERSION_MAJOR}::Qml
            Qt${QT_VERSION_MAJOR}::Network
            Qt${QT_VERSION_MAJOR}::SerialPort
            Qt${QT_VERSION_MAJOR}::OpenGL
            Qt${QT_VERSION_MAJOR}::OpenGLWidgets
            Qt${QT_VERSION_MAJOR}::WebSockets
            Qt${QT_VERSION_MAJOR}::Svg
            Poco::Foundation
            Poco::Net
            GUIElements
            Opengl32
            OSCTransmitter
            DataTypes
            BuildInNodes
            ${portaudio_LIBRARIES}
            ${QtNodes_LIBRARIES}
            ${Spdlog_LIBRARIES}
            ${ADS_LIBRARIES}
            ${Libltc_LIBRARIES}
            TimestampGenerator
            MediaManger
#            ModelDataBridge
            GraphSnapshotBridge
#            DelayListWidget
#            DockHub
            StatusContainer
            AppConfig
            BaseClass
            MqttClient
            MediaCore
            TimeLineBase    # 与 Flow 一致：时间轴视图 DLL（NODE_TIMELINE_SHARED 随链接传播）
            ClipPanelBase   # 与 Flow 一致：通用片段 UI 框架 DLL（2026-11-13）
            ArtnetService   # 与 Flow 一致：发送调度线程状态表（SendScheduler 2026-11-22）
)
# 与 Flow 一致：发送调度线程的 FFmpeg 解码（DMX 视频逐帧；SendScheduler 2026-11-22）
target_link_libraries(${HeadlessProjectName} PRIVATE
        "${FFMPEG_LIB_DIRS}/avformat.lib"
        "${FFMPEG_LIB_DIRS}/avcodec.lib"
        "${FFMPEG_LIB_DIRS}/avutil.lib")
# 设置主程序属性（品牌产物名：MergeLink.exe）
set_target_properties(${ProjectName} PROPERTIES
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME "${PRODUCT_EXE_NAME}"
)
# 设置 Headless 目标属性与输出名，与主程序一致（产物 MergeLink Runtime.exe）
set_target_properties(${HeadlessProjectName} PROPERTIES
    WIN32_EXECUTABLE TRUE
    OUTPUT_NAME "${HEADLESS_EXE_NAME}"
)

install(TARGETS ${ProjectName}
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
# 函数级注释：安装 Headless 目标到同一目录
install(TARGETS ${HeadlessProjectName}
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# 函数级注释：安装第三方节点/Clip 开发用 MergeLinkSDK（cmake --install --component MergeLinkSDK）
option(MERGE_LINK_INSTALL_SDK "Generate MergeLinkSDK install rules" ON)
if(MERGE_LINK_INSTALL_SDK)
    include("${CMAKE_SOURCE_DIR}/cmake/MergeLinkSDKInstall.cmake")
endif()

if(QT_VERSION_MAJOR EQUAL 6)
    qt_finalize_executable(${ProjectName})
    # 函数级注释：Qt6 下完成 Headless 目标的终结步骤
    qt_finalize_executable(${HeadlessProjectName})
endif()
if(WIN32)
    # Windows 下的处理逻辑
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin")
elseif(UNIX)

endif()

# ==================== i18n 翻译管线（2026-11-28）====================
# 单一 .qm 服务全程序（主程序 + 全部插件共用，context 按类名隔离）：
#   flow_update_translations —— 手动运行：lupdate 扫 src/ + main*.cpp 更新 flow_en.ts
#   flow_translations (ALL)  —— 每次构建：lrelease 编译全部 flow_<lang>.ts → bin/translations/
# 源文语言 = 中文（tr("中文")），简中界面无需翻译文件；其余语言加载 flow_<lang>.qm。
# 语言清单：en=英 ja=日 zh_TW=繁中(简→繁算法转换) fr=法
set(FLOW_LANGUAGES en ja zh_TW fr)
find_package(Qt${QT_VERSION_MAJOR} COMPONENTS LinguistTools REQUIRED)
if(NOT TARGET Qt${QT_VERSION_MAJOR}::lupdate OR NOT TARGET Qt${QT_VERSION_MAJOR}::lrelease)
    # 兜底：个别版本不提供导入 target 时，从 Qt bin 目录手动定位
    find_program(FLOW_LUPDATE_EXECUTABLE lupdate HINTS "${Qt${QT_VERSION_MAJOR}_DIR}/../../../bin")
    find_program(FLOW_LRELEASE_EXECUTABLE lrelease HINTS "${Qt${QT_VERSION_MAJOR}_DIR}/../../../bin")
    add_executable(Qt${QT_VERSION_MAJOR}::lupdate IMPORTED)
    add_executable(Qt${QT_VERSION_MAJOR}::lrelease IMPORTED)
    set_target_properties(Qt${QT_VERSION_MAJOR}::lupdate PROPERTIES IMPORTED_LOCATION "${FLOW_LUPDATE_EXECUTABLE}")
    set_target_properties(Qt${QT_VERSION_MAJOR}::lrelease PROPERTIES IMPORTED_LOCATION "${FLOW_LRELEASE_EXECUTABLE}")
endif()

set(FLOW_TS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/res/translations")
set(FLOW_TS_FILE "${FLOW_TS_DIR}/flow_en.ts")
set(FLOW_QM_OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin/translations")

# 手动目标：界面字符串增删后运行（ninja flow_update_translations / cmake --build build --target flow_update_translations）
add_custom_target(flow_update_translations
    COMMAND Qt${QT_VERSION_MAJOR}::lupdate
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/3rdParty/nodeeditor/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/headless_main.cpp"
        -ts "${FLOW_TS_FILE}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    COMMENT "lupdate: scanning src/ + main*.cpp -> flow_en.ts"
    VERBATIM
)

# ALL 目标：.ts 变化时重编 .qm（lrelease 毫秒级，随构建零负担）。
# 各语言 .ts 独立维护：flow_en.ts 由 lupdate 更新；其余语言为全量快照
# （新增词条后需重新走翻译流程合并，lrelease 对缺失串回退源文中文）。
set(FLOW_ALL_TS_FILES "")
set(FLOW_QM_COMMANDS "")
foreach(_lang ${FLOW_LANGUAGES})
    list(APPEND FLOW_ALL_TS_FILES "${FLOW_TS_DIR}/flow_${_lang}.ts")
    list(APPEND FLOW_QM_COMMANDS
        COMMAND Qt${QT_VERSION_MAJOR}::lrelease "${FLOW_TS_DIR}/flow_${_lang}.ts" -qm "${FLOW_QM_OUTPUT_DIR}/flow_${_lang}.qm")
endforeach()
add_custom_target(flow_translations ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${FLOW_QM_OUTPUT_DIR}"
    ${FLOW_QM_COMMANDS}
    DEPENDS ${FLOW_ALL_TS_FILES}
    COMMENT "lrelease: flow_{en,ja,zh_TW,fr}.ts -> bin/translations/"
    VERBATIM
)
add_dependencies(${ProjectName} flow_translations)
add_dependencies(${HeadlessProjectName} flow_translations)

# 安装：.qm 随程序分发（RuntimeLoader 在 exe 同目录 translations/ 下查找）
install(DIRECTORY "${FLOW_QM_OUTPUT_DIR}/"
    DESTINATION translations
    FILES_MATCHING PATTERN "*.qm"
)
