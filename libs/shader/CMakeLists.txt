# shader_translate: shader blobs -> SPIR-V (ADR-0006). Needs dxil-spirv fetched and built by
# scripts/fetch-dxil-spirv.sh; without it the library and its tool are not built.
set(HARNESS_DXIL_SPIRV_DIR "${CMAKE_SOURCE_DIR}/third_party/dxil-spirv" CACHE PATH
    "dxil-spirv source tree built by scripts/fetch-dxil-spirv.sh")
# Container inspection has no dependency and is always built (unit-tested).
add_library(shader_container STATIC src/container.cpp)
target_include_directories(shader_container PUBLIC include)
target_link_libraries(shader_container PRIVATE harness_options)

set(_dxs "${HARNESS_DXIL_SPIRV_DIR}")
set(_dxs_libs
    "${_dxs}/build/libdxil-spirv-c-static.a" "${_dxs}/build/libdxil-converter.a"
    "${_dxs}/build/libspirv-module.a" "${_dxs}/build/bc/libllvm-bc.a"
    "${_dxs}/build/third_party/libglslang-spirv-builder.a" "${_dxs}/build/third_party/libbc-decoder.a"
    "${_dxs}/build/third_party/libdxbc-spirv.a" "${_dxs}/build/libdxil-utils.a"
    "${_dxs}/build/libdxil-debug.a")
set(HARNESS_HAVE_DXIL_SPIRV ON)
foreach(l IN LISTS _dxs_libs)
    if(NOT EXISTS "${l}")
        set(HARNESS_HAVE_DXIL_SPIRV OFF)
    endif()
endforeach()
set(HARNESS_HAVE_DXIL_SPIRV ${HARNESS_HAVE_DXIL_SPIRV} PARENT_SCOPE)
if(NOT HARNESS_HAVE_DXIL_SPIRV)
    message(STATUS "dxil-spirv not built (run scripts/fetch-dxil-spirv.sh): shader_translate skipped")
    return()
endif()

add_library(shader_translate STATIC src/dxil_frontend.cpp src/translate.cpp)
target_link_libraries(shader_translate PUBLIC shader_container)
target_include_directories(shader_translate SYSTEM PRIVATE "${_dxs}")
target_link_libraries(shader_translate PRIVATE harness_options
                      -Wl,--start-group ${_dxs_libs} -Wl,--end-group)

add_executable(shader-translate "${CMAKE_SOURCE_DIR}/tools/shader-translate/main.cpp")
target_link_libraries(shader-translate PRIVATE shader_translate harness_common harness_options)
