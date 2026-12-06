cmake_minimum_required(VERSION 3.20)
project(Drop LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Portable single-EXE static CRT (/MT) on MSVC so no VC++ Redistributable is needed
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_executable(Drop WIN32
    src/main.cpp
    src/core/history.cpp
    src/core/theme.cpp
    src/net/downloader.cpp
    src/net/zip_inspector.cpp
    src/security/scanner.cpp
    src/subtitles/sub_engine.cpp
    src/vlc/vlc_launcher.cpp
    src/ui/renderer.cpp
    src/ui/window.cpp
    src/Drop.rc
)

target_include_directories(Drop PRIVATE
    src
)

target_compile_definitions(Drop PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

if(MSVC)
    target_compile_options(Drop PRIVATE
        /W4
        /permissive-
        /utf-8
        $<$<CONFIG:Release>:/O2 /GL /Gy>
    )
    target_link_options(Drop PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
endif()

target_link_libraries(Drop PRIVATE
    d2d1
    dwrite
    dwmapi
    winhttp
    ws2_32
    comdlg32
    shell32
    ole32
    shlwapi
    user32
    gdi32
    advapi32
)

set_target_properties(Drop PROPERTIES
    OUTPUT_NAME "Drop"
)

enable_testing()
add_executable(DropTests
    tests/drop_tests.cpp
    src/core/theme.cpp
    src/net/downloader.cpp
    src/subtitles/sub_engine.cpp
    src/ui/renderer.cpp
)
target_include_directories(DropTests PRIVATE src)
target_compile_definitions(DropTests PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(DropTests PRIVATE /W4 /permissive- /utf-8)
endif()
target_link_libraries(DropTests PRIVATE d2d1 dwrite winhttp user32 gdi32 shell32 advapi32 ole32)
add_test(NAME DropNativeTests COMMAND DropTests)
