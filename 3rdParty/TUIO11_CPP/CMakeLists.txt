# TUIO 1.1 C++ Reference Implementation (client side) — LGPL-3.0
# Source: https://github.com/mkalten/TUIO11_CPP (upstream, cloned 2026-12-28)
#
# Build policy: SHARED library only. LGPL-3.0 forbids static linking into the
# closed-source .node plugins; consumers link the import lib and load Tuio11.dll
# (same compliance model as Qt/poco in this repo). Server-side components
# (TuioServer/UdpSender/TcpSender/WebSockSender) and SDL demo apps are
# intentionally excluded — this target only serves TUIO clients.
cmake_minimum_required(VERSION 3.10)
set(Module_Name "Tuio11")
project(${Module_Name} LANGUAGES CXX)

set(TUIO_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(${Module_Name} SHARED
    TUIO/OscReceiver.cpp
    TUIO/UdpReceiver.cpp
    TUIO/TcpReceiver.cpp
    TUIO/TuioClient.cpp
    TUIO/TuioDispatcher.cpp
    TUIO/TuioManager.cpp
    # server side (used by TuioOutNode): manager + UDP/TCP/WebSocket senders
    TUIO/TuioServer.cpp
    TUIO/UdpSender.cpp
    TUIO/TcpSender.cpp
    TUIO/WebSockSender.cpp
    TUIO/TuioContainer.cpp
    TUIO/TuioPoint.cpp
    TUIO/TuioObject.cpp
    TUIO/TuioCursor.cpp
    TUIO/TuioBlob.cpp
    TUIO/TuioTime.cpp
    TUIO/OneEuroFilter.cpp
    # oscpack (bundled upstream): win32 networking + osc decoding
    oscpack/ip/IpEndpointName.cpp
    oscpack/ip/win32/NetworkingUtils.cpp
    oscpack/ip/win32/UdpSocket.cpp
    oscpack/osc/OscTypes.cpp
    oscpack/osc/OscReceivedElements.cpp
    oscpack/osc/OscPrintReceivedElements.cpp
    oscpack/osc/OscOutboundPacketStream.cpp
)

# MSVC x64 does not define the bare WIN32 macro; TUIO/oscpack platform guards
# (#ifdef WIN32) rely on it, so set it explicitly for both sides of the DLL
# boundary (consumers include these headers too).
target_compile_definitions(${Module_Name}
    PRIVATE LIB_EXPORT WIN32 _CRT_SECURE_NO_WARNINGS
    PUBLIC  WIN32 WIN32_LEAN_AND_MEAN NOMINMAX
)
target_link_libraries(${Module_Name} PRIVATE ws2_32 winmm)
target_include_directories(${Module_Name} PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/oscpack
)
# Client TUs spawn their own socket threads via Win32 API (TcpUtils.h) and use
# winsock sockets — link the runtime libs explicitly.
target_link_libraries(${Module_Name} PUBLIC ws2_32)

# oscpack public headers never include <windows.h>, yet UdpReceiver.h/TcpReceiver.h
# members and thread callbacks need DWORD/WINAPI/HANDLE. Upstream solves this via
# VS precompiled headers; with CMake we force-include a small prelude instead
# (keeps upstream sources unmodified).
target_compile_options(${Module_Name} PRIVATE
    "/FI${CMAKE_CURRENT_SOURCE_DIR}/TUIOMsvcPrelude.h"
)

set_target_properties(${Module_Name} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    OUTPUT_NAME "Tuio11"
)

# Upstream protocol dump tool: prints every TuioListener callback to stdout.
# Kept as a reference test client — same TuioClient state machine as the DLL.
add_executable(TuioDump TuioDump.cpp)
target_link_libraries(TuioDump PRIVATE ${Module_Name})
# Upstream sources include TUIO headers without the TUIO/ prefix.
target_include_directories(TuioDump PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/TUIO)
set_target_properties(TuioDump PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
