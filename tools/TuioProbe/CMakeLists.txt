cmake_minimum_required(VERSION 3.10)
set(Module_Name "TuioProbe")
project(${Module_Name} LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Core Network)

add_executable(${Module_Name}
    main.cpp
    ../../src/Common/Devices/TuioReceiver/TuioReceiver.cpp
    ../../src/Common/Devices/TuioReceiver/TuioReceiver.h
)

target_link_libraries(${Module_Name} PRIVATE
    Qt${QT_VERSION_MAJOR}::Core
    Qt${QT_VERSION_MAJOR}::Network
    Tuio11
)

set_target_properties(${Module_Name} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    OUTPUT_NAME "TuioProbe"
)

# Headless console app: no windowed subsystem, console output stays visible.
