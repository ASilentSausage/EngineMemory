cmake_minimum_required(VERSION 3.28)

project(engine_memory
    VERSION 0.1.0
    DESCRIPTION "Lightweight memory pool for game engines: refcounted small-object pool with cycle GC and chunk/slab large-object pool"
    LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(ENGINE_MEMORY_BUILD_TESTS "Build unit tests" ON)
option(ENGINE_MEMORY_BUILD_BENCH "Build benchmarks" ON)
option(ENGINE_MEMORY_BUILD_EXAMPLES "Build example program" ON)
option(ENGINE_MEMORY_ASAN "Enable AddressSanitizer (disables /RTC1 on MSVC)" OFF)
option(ENGINE_MEMORY_INSTALL "Generate install rules" ON)

# Unify the MSVC runtime across all targets (never mix /MT and /MD).
if(MSVC)
    if(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
        set(CMAKE_MSVC_RUNTIME_LIBRARY
            "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    endif()

    # /RTC1 (from the default Debug flags) conflicts with ASan.
    if(ENGINE_MEMORY_ASAN)
        string(REPLACE "/RTC1" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        add_compile_options(/fsanitize=address /Zi)
    endif()
endif()

add_library(engine_memory STATIC
    src/platform.cpp
    src/small_pool.cpp
    src/gc.cpp
    src/large_pool.cpp
    src/ecs_chunk.cpp
)
add_library(engine_memory::engine_memory ALIAS engine_memory)

target_include_directories(engine_memory
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_compile_definitions(engine_memory
    PUBLIC
        $<$<CONFIG:Debug>:ENGINE_MEMORY_DEBUG=1>
        $<$<NOT:$<CONFIG:Debug>>:ENGINE_MEMORY_DEBUG=0>
)

if(MSVC)
    # C++26: MSVC enables the latest language mode with /std:c++latest.
    # CMake does not yet map CXX_STANDARD 26 for MSVC, hence the explicit flag.
    target_compile_options(engine_memory
        PRIVATE
            /std:c++latest
            /W4
            /permissive-
            /Zc:__cplusplus
            /Zc:preprocessor
            /EHsc
            /utf-8
    )
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(engine_memory PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(ENGINE_MEMORY_BUILD_TESTS)
    enable_testing()
    add_executable(engine_memory_tests
        tests/test_main.cpp
        tests/test_small_pool.cpp
        tests/test_gc.cpp
        tests/test_large_pool.cpp
        tests/test_threads.cpp
    )
    target_link_libraries(engine_memory_tests PRIVATE engine_memory::engine_memory)
    if(MSVC)
        target_compile_options(engine_memory_tests PRIVATE
            /std:c++latest /W4 /permissive- /utf-8)
    endif()
    add_test(NAME engine_memory_tests COMMAND engine_memory_tests)
endif()

if(ENGINE_MEMORY_BUILD_BENCH)
    find_package(Threads REQUIRED)
    add_executable(engine_memory_bench bench/bench_main.cpp)
    target_link_libraries(engine_memory_bench PRIVATE engine_memory::engine_memory Threads::Threads)
    if(MSVC)
        target_compile_options(engine_memory_bench PRIVATE
            /std:c++latest /W4 /permissive- /utf-8)
    endif()
endif()

# ---------------------------------------------------------------------------
# Install / package export (find_package(engine_memory CONFIG REQUIRED))
# ---------------------------------------------------------------------------
if(ENGINE_MEMORY_BUILD_EXAMPLES)
    add_executable(engine_memory_example example/main.cpp)
    target_link_libraries(engine_memory_example PRIVATE engine_memory::engine_memory)
    if(MSVC)
        target_compile_options(engine_memory_example PRIVATE
            /std:c++latest /W4 /permissive- /utf-8)
    endif()
endif()

if(ENGINE_MEMORY_INSTALL)
    set(ENGINE_MEMORY_CMAKE_DIR
        "${CMAKE_INSTALL_LIBDIR}/cmake/engine_memory")

    install(TARGETS engine_memory
        EXPORT engine_memoryTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    )
    install(DIRECTORY include/
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    )
    install(EXPORT engine_memoryTargets
        FILE engine_memoryTargets.cmake
        NAMESPACE engine_memory::
        DESTINATION "${ENGINE_MEMORY_CMAKE_DIR}"
    )

    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/engine_memoryConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/engine_memoryConfig.cmake"
        INSTALL_DESTINATION "${ENGINE_MEMORY_CMAKE_DIR}"
    )
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/engine_memoryConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/engine_memoryConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/engine_memoryConfigVersion.cmake"
        DESTINATION "${ENGINE_MEMORY_CMAKE_DIR}"
    )
    install(FILES
        LICENSE
        README.md
        DESTINATION "${CMAKE_INSTALL_DOCDIR}"
    )
endif()
