add_executable(SequenceToFap main.cpp resources.qrc)
if(WIN32)
    configure_file(app_icon.rc.in "${CMAKE_CURRENT_BINARY_DIR}/SequenceToFap.rc" @ONLY)
    target_sources(SequenceToFap PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/SequenceToFap.rc")
endif()
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Svg)
target_compile_features(SequenceToFap PRIVATE cxx_std_20)
target_include_directories(SequenceToFap PRIVATE "${CMAKE_SOURCE_DIR}/src/Common/MediaCore")
target_link_directories(SequenceToFap PRIVATE "${FFMPEG_LIB_DIRS}")
target_link_libraries(SequenceToFap PRIVATE
    MediaCore
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Concurrent
    Qt${QT_VERSION_MAJOR}::Svg
    avcodec avutil)
set_target_properties(SequenceToFap PROPERTIES
    WIN32_EXECUTABLE TRUE
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/SequenceToFap"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/SequenceToFap"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/SequenceToFap"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_SOURCE_DIR}/SequenceToFap"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_SOURCE_DIR}/SequenceToFap")
