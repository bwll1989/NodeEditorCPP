cmake_minimum_required(VERSION 3.10)
project(TuioServe LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(TuioServe main.cpp)
target_link_libraries(TuioServe PRIVATE Tuio11)
set_target_properties(TuioServe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
