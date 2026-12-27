cmake_minimum_required(VERSION 3.20)
project(virtual_display_ultra LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(paddisplay_core STATIC
    src/capture.cpp
    src/device_profile.cpp
    src/encoder.cpp
    src/hdr_converter.cpp
    src/input_injector.cpp
    src/transport.cpp
    src/session.cpp
    src/vdd.cpp
)

target_include_directories(paddisplay_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/../shared/protocol"
)

target_compile_definitions(paddisplay_core PUBLIC
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    target_compile_options(paddisplay_core PUBLIC /W4 /utf-8 /EHsc)
endif()

target_link_libraries(paddisplay_core PUBLIC
    d3d11
    dxgi
    d3dcompiler
    mfplat
    mfuuid
    mf
    ws2_32
    winmm
    setupapi
    cfgmgr32
    user32
)

add_executable(vdu_host src/main.cpp)
target_link_libraries(vdu_host PRIVATE paddisplay_core)

add_executable(VirtualDisplayUltra WIN32 src/gui_main.cpp)
target_link_libraries(VirtualDisplayUltra PRIVATE
    paddisplay_core
    advapi32
    comctl32
    uxtheme
    dwmapi
    shell32
    ole32
)
