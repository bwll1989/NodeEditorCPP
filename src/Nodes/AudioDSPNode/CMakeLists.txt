cmake_minimum_required(VERSION 3.10)
set(Module_Name "AudioDSPNode")
project(${Module_Name})
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

string(TIMESTAMP BUILD_TS "%Y%m%d")
add_definitions(-DPLUGIN_VERSION="${BUILD_TS}")

# ---- 复用 FaustNode 的 JIT 编译栈（Faust 2.88.0 / LLVM 17 静态链入 faust.dll）----
set(FAUST_ROOT "C:/Program Files/Faust" CACHE PATH "Faust installation root")
if(NOT EXISTS "${FAUST_ROOT}/include/faust/dsp/llvm-dsp.h")
    message(FATAL_ERROR "Faust not found at ${FAUST_ROOT}. Set FAUST_ROOT to the Faust installation directory.")
endif()
message(STATUS "AudioDSPNode: found Faust at ${FAUST_ROOT}")

add_library(${Module_Name} SHARED
    PluginDefinition.hpp
    PluginDefinition.cpp
    # FaustNode 的模型/参数UI/音频线程（header-only 模型 + worker 实现），本模块直接编译一份
    ../FaustNode/FaustDataModel.hpp
    ../FaustNode/FaustParamUI.hpp
    ../FaustNode/FaustAudioWorker.hpp
    ../FaustNode/FaustAudioWorker.cpp
)

target_include_directories(${Module_Name} PRIVATE
    "${FAUST_ROOT}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../FaustNode"
)

target_link_libraries(${Module_Name} PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    ${QtNodes_LIBRARIES}
    GUIElements
    MediaManger
    AppConfig
    BaseClass
    DataTypes
    TimestampGenerator
    "${FAUST_ROOT}/lib/faust.lib"
)

target_compile_definitions(${Module_Name} PRIVATE
    UNTITLED_LIBRARY
    -DNODE_EDITOR_SHARED
    FAUST_SHARE_DIR="${FAUST_ROOT}/share/faust"
)

SET_TARGET_PROPERTIES(${Module_Name} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${PLUGIN_OUTPUT_DIRECTORY}"
    LIBRARY_OUTPUT_DIRECTORY "${PLUGIN_OUTPUT_DIRECTORY}"
    ARCHIVE_OUTPUT_DIRECTORY "${PLUGIN_OUTPUT_DIRECTORY}"
    PREFIX ""
    SUFFIX ".node")

# faust.dll 拷到 bin/（FaustNode 也做同样拷贝，copy_if_different 幂等）
add_custom_command(TARGET ${Module_Name} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${FAUST_ROOT}/lib/faust.dll"
        "${CMAKE_BINARY_DIR}/bin/faust.dll"
    COMMENT "AudioDSPNode: copying faust.dll to bin/"
    VERBATIM)
