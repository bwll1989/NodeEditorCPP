# ============================================================================
#  tools/SysInfoViewer —— 系统信息独立查看工具（tools/ 子项目之一）
# ----------------------------------------------------------------------------
#  由根 CMakeLists.txt 通过 add_subdirectory(tools/SysInfoViewer) 引入，
#  沿用父工程的 Qt 探测结果与 lfreist-hwinfo 包（3rdParty/hwinfo/install）。
#
#  【为什么独立成进程】hwinfo 的 GPU 后端按需加载 NVML/CUDA/OpenCL/ADLX
#  厂商库 + WMI/SMBIOS 查询，与主进程 OpenCV CUDA/OpenCL 存在 ICD 冲突
#  风险；独立 exe 完全隔离，MergeLink 菜单经 QProcess::startDetached 调起。
#
#  产物：SysInfoViewer.exe（WIN32 GUI 程序，输出至 build/bin 与主程序同目录）。
#
#  源文件说明：
#   - SystemInfoWidget.* —— 从 src/Widget/MenuBarWidget/ 迁入（git mv 保留历史）
#   - HwinfoSystemSampler.* —— 桥接层（C++23 TU）按源路径引用，主程序同样
#     编译该 TU（ResourceMonitorWidget 用），两目标各自独立实例化
# ============================================================================
cmake_minimum_required(VERSION 3.10)

set(Module_Name "SysInfoViewer")
project(${Module_Name} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

set(SYSINFO_SOURCES
        main.cpp
        SystemInfoWidget.cpp
        SystemInfoWidget.h
        resources.qrc
        app.rc
        "${CMAKE_SOURCE_DIR}/src/Common/Devices/ResourceMonitor/HwinfoSystemSampler.cpp"
        "${CMAKE_SOURCE_DIR}/src/Common/Devices/ResourceMonitor/HwinfoSystemSampler.hpp"
)

add_executable(${Module_Name} ${SYSINFO_SOURCES})

# 唯一 C++23 编译单元（hwinfo v2 头依赖 std::expected/std::format）
set_source_files_properties("${CMAKE_SOURCE_DIR}/src/Common/Devices/ResourceMonitor/HwinfoSystemSampler.cpp" PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON)

target_link_libraries(${Module_Name} PRIVATE
        Qt${QT_VERSION_MAJOR}::Core
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Widgets
        ${OpenCV_LIBRARIES}
        lfreist-hwinfo::hwinfo
)

set_target_properties(${Module_Name} PROPERTIES
        WIN32_EXECUTABLE TRUE
        OUTPUT_NAME SysInfoViewer
)