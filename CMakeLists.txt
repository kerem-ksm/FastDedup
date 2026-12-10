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
option(FASTDEDUP_WARNINGS_AS_ERRORS "Treat warnings as errors" ON)
option(FASTDEDUP_SANITIZE_ADDRESS "Build with AddressSanitizer + UBSan (GCC/Clang, not MinGW)" OFF)
option(FASTDEDUP_SANITIZE_THREAD  "Build with ThreadSanitizer (GCC/Clang, not MinGW)" OFF)
set(FASTDEDUP_TEST_TIMEOUT 120 CACHE STRING "Per-test timeout in seconds")

if(FASTDEDUP_SANITIZE_ADDRESS AND FASTDEDUP_SANITIZE_THREAD)
    message(FATAL_ERROR "ASan and TSan cannot be combined in one binary: enable only one of "
                        "FASTDEDUP_SANITIZE_ADDRESS / FASTDEDUP_SANITIZE_THREAD")
endif()
if((FASTDEDUP_SANITIZE_ADDRESS OR FASTDEDUP_SANITIZE_THREAD) AND (MSVC OR WIN32))
    message(FATAL_ERROR "Sanitizer builds are supported on Linux/macOS with GCC or Clang only")
endif()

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
        target_compile_definitions(fastdedup_options INTERFACE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    else()
        target_compile_definitions(fastdedup_options INTERFACE _POSIX_C_SOURCE=200809L)
        if(APPLE)  # _POSIX_C_SOURCE alone hides Darwin APIs (st_mtimespec, sysconf names)
            target_compile_definitions(fastdedup_options INTERFACE _DARWIN_C_SOURCE)
        endif()
    endif()
    if(FASTDEDUP_WARNINGS_AS_ERRORS)
        target_compile_options(fastdedup_options INTERFACE -Werror)
    endif()
    if(FASTDEDUP_SANITIZE_ADDRESS)
        # Any UBSan report aborts the test instead of only printing a warning.
        set(_fd_san -fsanitize=address,undefined -fno-sanitize-recover=all)
    elseif(FASTDEDUP_SANITIZE_THREAD)
        set(_fd_san -fsanitize=thread)
    endif()
    if(_fd_san)
        target_compile_options(fastdedup_options INTERFACE ${_fd_san} -fno-omit-frame-pointer -g)
        target_link_options(fastdedup_options INTERFACE ${_fd_san})
    endif()
endif()

target_include_directories(fastdedup_options INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

if(NOT WIN32)
    set(THREADS_PREFER_PTHREAD_FLAG ON)
    find_package(Threads REQUIRED)
    target_link_libraries(fastdedup_options INTERFACE Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# Core library (everything except main.c, so tests can link against it)
# ---------------------------------------------------------------------------
set(FASTDEDUP_CORE_SOURCES
    src/actions.c
    src/arena.c
    src/cli.c
    src/hashtable.c
    src/pathpool.c
    src/pipeline.c
    src/report.c
    src/threadpool.c
    src/sha256.c
    src/utf.c
    src/walker.c
    src/platform/platform_common.c
)

if(WIN32)
    list(APPEND FASTDEDUP_CORE_SOURCES src/platform/platform_win32.c)
else()
    list(APPEND FASTDEDUP_CORE_SOURCES src/platform/platform_posix.c)
endif()

add_library(fastdedup_core STATIC ${FASTDEDUP_CORE_SOURCES})
target_link_libraries(fastdedup_core PUBLIC fastdedup_options)
if(WIN32)
    target_link_libraries(fastdedup_core PUBLIC shell32)  # CommandLineToArgvW
endif()

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
add_executable(fastdedup src/main.c)
target_link_libraries(fastdedup PRIVATE fastdedup_core)
install(TARGETS fastdedup RUNTIME DESTINATION bin)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(FASTDEDUP_BUILD_TESTS)
    enable_testing()
    function(fastdedup_add_test name)
        add_executable(${name} tests/${name}.c)
        target_link_libraries(${name} PRIVATE fastdedup_core)
        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES TIMEOUT ${FASTDEDUP_TEST_TIMEOUT})
    endfunction()

    fastdedup_add_test(test_arena)
    fastdedup_add_test(test_pathpool)
    fastdedup_add_test(test_hashtable)
    fastdedup_add_test(test_sha256)
    fastdedup_add_test(test_utf8)
    fastdedup_add_test(test_platform)
    fastdedup_add_test(test_pipeline)
    fastdedup_add_test(test_cli)
    fastdedup_add_test(test_threads)
    fastdedup_add_test(test_threadpool)
    fastdedup_add_test(test_parallel)
    fastdedup_add_test(test_actions)
endif()
