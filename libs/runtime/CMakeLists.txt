# Replacement DLLs for console-only modules (PE32+, x86_64-pc-windows-msvc, no CRT, MIT).
# Each module lives in its own directory; shared diagnostics are in common/.
#
# harness_runtime_dll(<dll stem> <variant dir> SOURCES <files...> DEF <file> [DEFINES <-D...>])
#   builds ${CMAKE_BINARY_DIR}/runtime/<variant dir>/<stem>.dll and <stem>.lib.

find_program(HARNESS_PE_CLANG NAMES clang-19 clang REQUIRED)
find_program(HARNESS_LLVM_DLLTOOL NAMES llvm-dlltool-19 llvm-dlltool HINTS /usr/lib/llvm-19/bin
             REQUIRED)

add_library(runtime_common_headers INTERFACE)
target_include_directories(runtime_common_headers INTERFACE common/include)

set(HARNESS_RUNTIME_COMMON "${CMAKE_CURRENT_SOURCE_DIR}/common")
set(HARNESS_RUNTIME_IMPORT "${CMAKE_BINARY_DIR}/runtime/import")
set(HARNESS_RUNTIME_CXX "${HARNESS_PE_CLANG}" --target=x86_64-pc-windows-msvc -std=c++23
    -fuse-ld=lld -nostdlib -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics
    -fno-stack-protector -mno-stack-arg-probe -O2 -g -Wall -Wextra -Wpedantic
    -I "${HARNESS_RUNTIME_COMMON}/include" -Wl,/Brepro)
if(HARNESS_WERROR)
    list(APPEND HARNESS_RUNTIME_CXX -Werror)
endif()

foreach(dll kernel32 kernelbase)
    add_custom_command(
        OUTPUT "${HARNESS_RUNTIME_IMPORT}/${dll}.lib"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${HARNESS_RUNTIME_IMPORT}"
        COMMAND "${HARNESS_LLVM_DLLTOOL}" -m i386:x86-64 -d "${HARNESS_RUNTIME_COMMON}/${dll}.def"
                -l "${HARNESS_RUNTIME_IMPORT}/${dll}.lib"
        DEPENDS "${HARNESS_RUNTIME_COMMON}/${dll}.def"
        COMMENT "Import library ${dll}.lib for the runtime DLLs"
        VERBATIM)
endforeach()
# Custom-command outputs attach only to targets of the same directory: this target owns them,
# and every DLL target depends on it.
add_custom_target(runtime_import_libs
                  DEPENDS "${HARNESS_RUNTIME_IMPORT}/kernel32.lib" "${HARNESS_RUNTIME_IMPORT}/kernelbase.lib")

# Shared runtime headers: every PE module depends on all of them (the custom command does not scan
# includes; a hand-listed set missed one and left a DLL stale, 2026-11-30).
file(GLOB HARNESS_RUNTIME_COMMON_HEADERS CONFIGURE_DEPENDS "${HARNESS_RUNTIME_COMMON}/include/rt/*.hpp")
function(harness_runtime_dll stem variant)
    cmake_parse_arguments(R "" "DEF" "SOURCES;DEFINES;INCLUDES;DEPENDS" ${ARGN})
    set(out "${CMAKE_BINARY_DIR}/runtime/${variant}")
    set(includes)
    foreach(dir IN LISTS R_INCLUDES)
        list(APPEND includes -I "${dir}")
    endforeach()
    set(libs "${HARNESS_RUNTIME_IMPORT}/kernel32.lib" "${HARNESS_RUNTIME_IMPORT}/kernelbase.lib")
    set(sources ${R_SOURCES} "${HARNESS_RUNTIME_COMMON}/src/crt.cpp")
    add_custom_command(
        OUTPUT "${out}/${stem}.dll" "${out}/${stem}.lib"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${out}"
        COMMAND ${HARNESS_RUNTIME_CXX} ${includes} ${R_DEFINES} "-DRT_DLL_NAME=\"${stem}.dll\""
                -shared -o "${out}/${stem}.dll"
                ${sources} ${libs} "-Wl,/def:${R_DEF}" -Wl,/entry:_DllMainCRTStartup
                "-Wl,/implib:${out}/${stem}.lib"
        DEPENDS ${sources} "${R_DEF}" ${libs} ${R_DEPENDS}
                ${HARNESS_RUNTIME_COMMON_HEADERS}
        COMMENT "Runtime module ${variant}/${stem}.dll"
        VERBATIM)
endfunction()

# Vulkan headers for the freestanding PE builds: a directory with only vulkan/ and vk_video/, so
# that -I does not bring glibc's headers (stdint.h and friends) ahead of clang's own.
set(HARNESS_RUNTIME_VK_INCLUDE "${CMAKE_BINARY_DIR}/runtime/vk-include")
find_path(HARNESS_VULKAN_INCLUDE vulkan/vulkan_core.h REQUIRED)
file(MAKE_DIRECTORY "${HARNESS_RUNTIME_VK_INCLUDE}")
foreach(sub vulkan vk_video)
    if(NOT EXISTS "${HARNESS_RUNTIME_VK_INCLUDE}/${sub}")
        file(CREATE_LINK "${HARNESS_VULKAN_INCLUDE}/${sub}" "${HARNESS_RUNTIME_VK_INCLUDE}/${sub}" SYMBOLIC)
    endif()
endforeach()

add_subdirectory(xmem)
add_subdirectory(xgameruntime)
add_subdirectory(gameinput)
add_subdirectory(xcrdapi)
add_subdirectory(d3d12_xs)
add_subdirectory(xg)
add_subdirectory(acphal)
add_subdirectory(xapu)
add_subdirectory(chad)
