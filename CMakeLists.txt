cmake_minimum_required(VERSION 3.20)

project(FastDedup
    VERSION 0.1.0
    DESCRIPTION "High-performance multithreaded duplicate file finder"
    LANGUAGES C)

# ---------------------------------------------------------------------------
# Language standard
# ---------------------------------------------------------------------------
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(FASTDEDUP_BUILD_TESTS "Build unit tests"                ON)
option(FASTDEDUP_WARNINGS_AS_ERRORS "Treat warnings as errors" OFF)
option(FASTDEDUP_SANITIZE "Enable ASan/UBSan (GCC/Clang only)" OFF)

# ---------------------------------------------------------------------------
# Common compile settings (interface target shared by all FastDedup targets)
# ---------------------------------------------------------------------------
add_library(fastdedup_options INTERFACE)

if(MSVC)
    target_compile_options(fastdedup_options INTERFACE /W4 /utf-8 /experimental:c11atomics)
    target_compile_definitions(fastdedup_options INTERFACE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    if(FASTDEDUP_WARNINGS_AS_ERRORS)
        target_compile_options(fastdedup_options INTERFACE /WX)
    endif()
else()
    target_compile_options(fastdedup_options INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
    target_compile_definitions(fastdedup_options INTERFACE _FILE_OFFSET_BITS=64)
    if(WIN32)  # MinGW
        target_compile_definitions(fastdedup_options INTERFACE UNICODE _UNICODE)
    else()
        target_compile_definitions(fastdedup_options INTERFACE _POSIX_C_SOURCE=200809L)
    endif()
    if(FASTDEDUP_WARNINGS_AS_ERRORS)
        target_compile_options(fastdedup_options INTERFACE -Werror)
    endif()
    if(FASTDEDUP_SANITIZE)
        target_compile_options(fastdedup_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(fastdedup_options INTERFACE -fsanitize=address,undefined)
    endif()
endif()

target_include_directories(fastdedup_options INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(NOT WIN32)
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads REQUIRED)
    target_link_libraries(fastdedup_options INTERFACE Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# Sources (skeleton: targets are created once source files exist)
# See docs/ARCHITECTURE.md §9 for the planned module layout.
# ---------------------------------------------------------------------------
file(GLOB FASTDEDUP_CORE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c)
list(REMOVE_ITEM FASTDEDUP_CORE_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c)

if(WIN32)
    set(FASTDEDUP_PLATFORM_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/platform_win32.c)
else()
    set(FASTDEDUP_PLATFORM_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/platform_posix.c)
endif()

if(FASTDEDUP_CORE_SOURCES AND EXISTS ${FASTDEDUP_PLATFORM_SOURCES})
    # Core library: everything except main.c, so tests can link against it.
    add_library(fastdedup_core STATIC ${FASTDEDUP_CORE_SOURCES} ${FASTDEDUP_PLATFORM_SOURCES})
    target_link_libraries(fastdedup_core PUBLIC fastdedup_options)

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c)
        add_executable(fastdedup src/main.c)
        target_link_libraries(fastdedup PRIVATE fastdedup_core)
        install(TARGETS fastdedup RUNTIME DESTINATION bin)
    endif()

    if(FASTDEDUP_BUILD_TESTS)
        enable_testing()
        file(GLOB FASTDEDUP_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.c)
        foreach(test_src IN LISTS FASTDEDUP_TEST_SOURCES)
            get_filename_component(test_name ${test_src} NAME_WE)
            add_executable(${test_name} ${test_src})
            target_link_libraries(${test_name} PRIVATE fastdedup_core)
            add_test(NAME ${test_name} COMMAND ${test_name})
        endforeach()
    endif()
else()
    message(STATUS "FastDedup: no sources yet (skeleton only) - nothing to build.")
endif()
