# Standalone project: build one diagnostic stub DLL per *.spec file (cmake/StubDll.cmake).
#
#   cmake -S tools/stub-dlls -B <build> -G Ninja -DSTUB_SPEC_DIR=<dir> -DSTUB_OUTPUT_DIR=<dir>
#   cmake --build <build>
#
# A spec named <module>.dll.spec produces <module>.dll in STUB_OUTPUT_DIR. Specs and DLLs
# derived from a third-party title belong outside this repository (docs/AUTHORIZATION.md).
cmake_minimum_required(VERSION 3.28)
project(stub_dlls LANGUAGES NONE)

if(NOT STUB_SPEC_DIR OR NOT STUB_OUTPUT_DIR)
    message(FATAL_ERROR "Set STUB_SPEC_DIR and STUB_OUTPUT_DIR")
endif()
find_program(HARNESS_PE_CLANG NAMES clang-19 clang REQUIRED)
find_program(HARNESS_LLVM_DLLTOOL NAMES llvm-dlltool-19 llvm-dlltool HINTS /usr/lib/llvm-19/bin
             REQUIRED)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/StubDll.cmake")

set(kernel32 "${CMAKE_BINARY_DIR}/kernel32.lib")
add_custom_command(
    OUTPUT "${kernel32}"
    COMMAND "${HARNESS_LLVM_DLLTOOL}" -m i386:x86-64 -d "${CMAKE_CURRENT_SOURCE_DIR}/kernel32.def"
            -l "${kernel32}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/kernel32.def"
    VERBATIM)

file(GLOB specs CONFIGURE_DEPENDS "${STUB_SPEC_DIR}/*.spec")
if(NOT specs)
    message(FATAL_ERROR "No *.spec files in ${STUB_SPEC_DIR}")
endif()
set(outputs)
foreach(spec IN LISTS specs)
    get_filename_component(dll "${spec}" NAME)
    string(REGEX REPLACE "\\.spec$" "" dll "${dll}")
    harness_stub_dll(DLL "${dll}" SPEC "${spec}" OUTPUT_DIR "${STUB_OUTPUT_DIR}"
                     KERNEL32_LIB "${kernel32}" DLL_VAR out)
    list(APPEND outputs "${out}")
endforeach()
add_custom_target(stubs ALL DEPENDS ${outputs})
