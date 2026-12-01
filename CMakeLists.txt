cmake_minimum_required(VERSION 3.28)

# Custom build type: optimized, debug info, assertions kept (no NDEBUG). Must be defined
# before project(): enabling the language creates these cache entries empty for the active
# custom configuration, after which a CACHE set() is a no-op.
set(CMAKE_CXX_FLAGS_RELWITHASSERTS "-O2 -g" CACHE STRING "C++ flags for RelWithAsserts")
set(CMAKE_EXE_LINKER_FLAGS_RELWITHASSERTS "" CACHE STRING "Linker flags for RelWithAsserts")
set(CMAKE_SHARED_LINKER_FLAGS_RELWITHASSERTS "" CACHE STRING "Linker flags for RelWithAsserts")
mark_as_advanced(CMAKE_CXX_FLAGS_RELWITHASSERTS CMAKE_EXE_LINKER_FLAGS_RELWITHASSERTS
                 CMAKE_SHARED_LINKER_FLAGS_RELWITHASSERTS)

project(phase0_harness VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF) # no C++ modules here; skips dependency scanning

option(HARNESS_WERROR "Treat compiler warnings as errors (CI presets)" OFF)
option(HARNESS_BUILD_TESTS "Build unit tests (needs doctest-dev)" ON)
set(HARNESS_PRESET "" CACHE STRING "CMake preset used for this build tree (recorded in results)")
set(HARNESS_RESULTS_DIR "${CMAKE_SOURCE_DIR}/results" CACHE PATH
    "Default results directory baked into the tools (override with --results-dir)")

if(NOT CMAKE_BUILD_TYPE)
    message(FATAL_ERROR "Set CMAKE_BUILD_TYPE (use a preset: debug, release, release-with-asserts)")
endif()

include(cmake/Warnings.cmake)
include(cmake/GitInfo.cmake)
include(cmake/BuildInfo.cmake)

add_subdirectory(libs/common)
add_subdirectory(libs/loader)
add_subdirectory(libs/runtime)
add_subdirectory(libs/shader)
add_subdirectory(tools/topology)
add_subdirectory(tools/vkmem-inventory)
add_subdirectory(tools/vkcaps-inventory)
add_subdirectory(tools/executable-inspector)
add_subdirectory(tools/ttdb-resource-sizes)
add_subdirectory(bench/pcie)
add_subdirectory(bench/memread)

if(HARNESS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    # cpu/gpu/contract labels for every test, after all directories are processed.
    include(cmake/TestLabels.cmake)
    cmake_language(DEFER CALL fitgirl_label_tests "${CMAKE_SOURCE_DIR}")
endif()
