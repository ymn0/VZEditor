cmake_minimum_required(VERSION 3.10)
project(vzwin C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if (NOT WIN32)
    message(WARNING
        "vzwin targets the Win32 console API (windows.h) and will not "
        "build for a non-Windows target. Cross-compile with MinGW-w64 "
        "(x86_64-w64-mingw32-gcc) or build on Windows with MSVC.")
endif()

add_executable(vzwin
    src/main.c
    src/editor.c
    src/fileio.c
    src/screen.c
    src/input.c
    src/strutil.c
)

if (MSVC)
    target_compile_options(vzwin PRIVATE /W4 /utf-8)
else()
    target_compile_options(vzwin PRIVATE -Wall -Wextra)
endif()

target_compile_definitions(vzwin PRIVATE UNICODE _UNICODE)
