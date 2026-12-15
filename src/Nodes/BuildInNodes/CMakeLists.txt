# 模块：BuildInNodes
# 说明：将内置节点统一编译成静态库，供主工程或其它模块链接使用

cmake_minimum_required(VERSION 3.10)
project(BuildInNodes LANGUAGES CXX)

# 启用 Qt 的自动处理（如需）
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 查找 Qt（兼容 Qt5/Qt6），补齐 Network 组件
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Core Gui Widgets Network OpenGL OpenGLWidgets )
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Core Gui Widgets Network OpenGL OpenGLWidgets )

# 查找 OpenCV（WindowDisplayModel 等节点使用 cv::Mat）
find_package(OpenCV REQUIRED)

# 源文件列表
set(BuildInNodes_sources
        AudioInDataModel.cpp
        AudioInDataModel.hpp
        AudioOutDataModel.cpp
        AudioOutDataModel.hpp
        ImageInDataModel.cpp
        ImageInDataModel.hpp
        ImageOutDataModel.cpp
        ImageOutDataModel.hpp
        VariableInDataModel.cpp
        VariableInDataModel.hpp
        VariableOutDataModel.cpp
        VariableOutDataModel.hpp
        ContainerDataModel.cpp
        ContainerDataModel.hpp
        BoolSourceDataModel.hpp
        ToggleSourceDataModel.hpp
        TriggerSourceDataModel.hpp
        StringSourceDataModel.hpp
        IntSourceDataModel.hpp
        FloatSourceDataModel.hpp
        VecSourceDataModel.hpp
        VecSourceInterface.hpp
        BuildInNodes.hpp
        ImageShowModel.cpp
        ImageShowModel.hpp
        WindowDisplayModel.cpp
        WindowDisplayModel.hpp
        ToJsonDataModel.hpp
        FromJsonDataModel.hpp
        FloatVariableDataModel.hpp
        IntVariableDataModel.hpp
        BoolVariableDataModel.hpp
        ToggleVariableDataModel.hpp
        StringVariableDataModel.hpp
)

# 生成静态库（也可改为 SHARED，如需导出符号）
add_library(BuildInNodes STATIC ${BuildInNodes_sources})

# 链接 Qt、QtNodes，并补齐 Qt::Network 与 OSCTransmitter
target_link_libraries(BuildInNodes PRIVATE
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::Gui
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Network
    Qt${QT_VERSION_MAJOR}::OpenGL
    Qt${QT_VERSION_MAJOR}::OpenGLWidgets
    ${QtNodes_LIBRARIES}
    ${Qtpropertybrowser_LIBRARIES}
    PropertyTreeWidget
    OSCTransmitter
    DataTypes
    GUIElements
    StatusContainer
    BaseClass
    TimestampGenerator
)

# BuildInNodes 内部实现使用 OpenCV；对静态库而言需要向上游传播链接依赖
target_link_libraries(BuildInNodes PUBLIC ${OpenCV_LIBRARIES})

# 暴露包含目录；INSTALL_INTERFACE 供 MergeLinkSDK install(EXPORT) 使用
# Container 依赖 CustomDataFlowGraphModel（主程序目标提供符号）
target_include_directories(BuildInNodes PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include/Common/BuildInNodes>
)
target_include_directories(BuildInNodes PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/src/Widget/NodeWidget
    ${CMAKE_SOURCE_DIR}/src/Widget/PortEditWidget
)

# 编译定义（与工程中节点模块保持一致，必要时可调整）
target_compile_definitions(BuildInNodes PRIVATE -DNODE_EDITOR_SHARED)
