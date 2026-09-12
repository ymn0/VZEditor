cmake_minimum_required(VERSION 3.10)
project(vzeditor C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(VZ_BUILD_TESTS "Build the portable core self-tests" OFF)
# Kept for anyone still passing the old name.
option(VZWIN_BUILD_TESTS "Deprecated alias for VZ_BUILD_TESTS" OFF)
if (VZWIN_BUILD_TESTS)
    set(VZ_BUILD_TESTS ON)
endif()

# ---------------------------------------------------------------------
# The editor itself. Everything here is portable C; what is not sits
# behind platform.h and has one implementation per platform below.
# ---------------------------------------------------------------------
set(VZ_CORE_SOURCES          # no OS at all: the self-tests link these
    src/editor.c
    src/regex.c
    src/strutil.c
    src/mexpr.c
    src/mvar.c
    src/mcmd.c
    src/minterp.c
    src/fileinfo.c
)

set(VZ_APP_SOURCES           # portable, but part of the running editor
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
    set(VZ_PLATFORM_DIR src/platform/win32)
    set(VZ_EXE_NAME vzwin)
else()
    set(VZ_PLATFORM_DIR src/platform/posix)
    set(VZ_EXE_NAME vz)
endif()

file(GLOB VZ_PLATFORM_SOURCES ${VZ_PLATFORM_DIR}/*.c)
# The code-page, file-system and odds-and-ends backends carry no
# terminal state, so the tests can link them too.
set(VZ_PLATFORM_LIB_SOURCES ${VZ_PLATFORM_SOURCES})
list(FILTER VZ_PLATFORM_LIB_SOURCES EXCLUDE REGEX "term_")

add_executable(${VZ_EXE_NAME}
    ${VZ_CORE_SOURCES} ${VZ_APP_SOURCES} ${VZ_PLATFORM_SOURCES})
target_include_directories(${VZ_EXE_NAME} PRIVATE src)

if (MSVC)
    target_compile_options(${VZ_EXE_NAME} PRIVATE /W4 /utf-8)
else()
    target_compile_options(${VZ_EXE_NAME} PRIVATE -Wall -Wextra)
endif()

if (WIN32)
    target_compile_definitions(${VZ_EXE_NAME} PRIVATE UNICODE _UNICODE)
else()
    target_compile_definitions(${VZ_EXE_NAME} PRIVATE _DEFAULT_SOURCE _GNU_SOURCE)
    # iconv is inside glibc; elsewhere it is a library of its own.
    find_library(VZ_ICONV_LIB iconv)
    if (VZ_ICONV_LIB)
        target_link_libraries(${VZ_EXE_NAME} PRIVATE ${VZ_ICONV_LIB})
    endif()
endif()

# ---------------------------------------------------------------------
# Self-tests. These run wherever a C compiler does, which is how the
# logic gets exercised when no Windows machine is at hand.
# ---------------------------------------------------------------------
if (VZ_BUILD_TESTS)
    enable_testing()
    add_executable(test_core
        tests/test_core.c tests/stubs.c
        ${VZ_CORE_SOURCES} src/encoding.c ${VZ_PLATFORM_LIB_SOURCES})
    target_include_directories(test_core PRIVATE src)
    if (MSVC)
        target_compile_options(test_core PRIVATE /W4 /utf-8)
    else()
        target_compile_options(test_core PRIVATE -Wall -Wextra)
        if (NOT WIN32)
            target_compile_definitions(test_core PRIVATE _DEFAULT_SOURCE _GNU_SOURCE)
        endif()
    endif()
    if (NOT WIN32)
        find_library(VZ_ICONV_LIB iconv)
        if (VZ_ICONV_LIB)
            target_link_libraries(test_core PRIVATE ${VZ_ICONV_LIB})
        endif()
    endif()
    add_test(NAME core COMMAND test_core)
endif()
