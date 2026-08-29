cmake_minimum_required(VERSION 3.10)
project(vzwin C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(VZWIN_BUILD_TESTS "Build the portable core self-tests" OFF)

# The core (buffer, regex, UTF-8) is portable C; only the console,
# encoding and command layers need Win32.
set(VZWIN_CORE_SOURCES
    src/editor.c
    src/regex.c
    src/strutil.c
    src/mexpr.c
    src/mvar.c
    src/mcmd.c
    src/minterp.c
    src/fileinfo.c
)

set(VZWIN_WIN32_SOURCES
    src/main.c
    src/fileio.c
    src/encoding.c
    src/screen.c
    src/input.c
    src/prompt.c
    src/command.c
    src/macro.c
    src/mfunc.c
    src/filer.c
)

if (WIN32)
    add_executable(vzwin ${VZWIN_CORE_SOURCES} ${VZWIN_WIN32_SOURCES})
    if (MSVC)
        target_compile_options(vzwin PRIVATE /W4 /utf-8)
    else()
        target_compile_options(vzwin PRIVATE -Wall -Wextra)
    endif()
    target_compile_definitions(vzwin PRIVATE UNICODE _UNICODE)
else()
    message(STATUS
        "Not a Windows target: skipping the vzwin executable. "
        "Configure with -DVZWIN_BUILD_TESTS=ON to build the portable "
        "core self-tests, or cross-compile with MinGW-w64.")
endif()

if (VZWIN_BUILD_TESTS)
    enable_testing()
    add_executable(test_core tests/test_core.c tests/stubs.c ${VZWIN_CORE_SOURCES})
    target_include_directories(test_core PRIVATE src)
    if (NOT MSVC)
        target_compile_options(test_core PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME core COMMAND test_core)
endif()
