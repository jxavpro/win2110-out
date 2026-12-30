cmake_minimum_required(VERSION 3.20)
project(win2110_out LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(win2110_out
    src/main.cpp
)

target_include_directories(win2110_out PRIVATE src)

target_compile_definitions(win2110_out PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    UNICODE
    _UNICODE
)

if(MSVC)
    target_compile_options(win2110_out PRIVATE
        /O2
        /W3
        /EHsc
        /utf-8
        /arch:AVX2
    )
endif()

target_link_libraries(win2110_out PRIVATE
    ws2_32
    winmm
    d3d11
    dxgi
    d3dcompiler
    gdi32
    user32
    ole32
    avrt
    iphlpapi
    uuid
)
