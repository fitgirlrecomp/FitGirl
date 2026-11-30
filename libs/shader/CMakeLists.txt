# shader_translate: shader blobs -> SPIR-V (ADR-0006). Needs dxil-spirv fetched and built by
# scripts/fetch-dxil-spirv.sh; without it the library and its tool are not built.
set(HARNESS_DXIL_SPIRV_DIR "${CMAKE_SOURCE_DIR}/third_party/dxil-spirv" CACHE PATH
    "dxil-spirv source tree built by scripts/fetch-dxil-spirv.sh")
# Container inspection has no dependency and is always built (unit-tested).
add_library(shader_container STATIC src/container.cpp)
target_include_directories(shader_container PUBLIC include)
target_link_libraries(shader_container PRIVATE harness_options)

# RDNA2 frontend (own code, no dependency): decoder first; always built (unit-tested against
# llvm-mc as the oracle, tests/test_rdna_decode.cpp).
add_library(shader_rdna STATIC src/rdna/decode.cpp src/rdna/interp.cpp src/rdna/resource.cpp
                               src/rdna/translate.cpp)
target_include_directories(shader_rdna PUBLIC include)
target_link_libraries(shader_rdna PRIVATE harness_options)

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

add_library(shader_translate STATIC src/dxil_frontend.cpp src/translate.cpp src/c_api.cpp
                                    src/rdna_c_api.cpp)
target_link_libraries(shader_translate PUBLIC shader_container shader_rdna)
target_include_directories(shader_translate SYSTEM PRIVATE "${_dxs}")
target_link_libraries(shader_translate PRIVATE harness_options
                      -Wl,--start-group ${_dxs_libs} -Wl,--end-group)

add_executable(shader-translate "${CMAKE_SOURCE_DIR}/tools/shader-translate/main.cpp")
target_link_libraries(shader-translate PRIVATE shader_translate harness_common harness_options)

# xshader.dll (Windows x64, MinGW-w64) for d3d12_xs: built when the MinGW dxil-spirv build exists.
set(_dxs_mingw "${_dxs}/build-mingw")
find_program(HARNESS_MINGW_CXX x86_64-w64-mingw32-g++-posix)
if(HARNESS_MINGW_CXX AND EXISTS "${_dxs_mingw}/libdxil-spirv-c-static.a")
    include(ExternalProject)
    set(HARNESS_XSHADER_DLL "${CMAKE_BINARY_DIR}/runtime/xshader/xshader.dll" CACHE INTERNAL "")
    ExternalProject_Add(xshader_pe
        SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/pe"
        BINARY_DIR "${CMAKE_CURRENT_BINARY_DIR}/pe"
        CMAKE_ARGS -G Ninja -DCMAKE_BUILD_TYPE=Release
                   "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_SOURCE_DIR}/cmake/toolchain-mingw-w64.cmake"
                   "-DSHADER_SRC=${CMAKE_CURRENT_SOURCE_DIR}"
                   "-DDXIL_SPIRV_BUILD=${_dxs_mingw}" "-DDXIL_SPIRV_SOURCE=${_dxs}"
                   "-DCMAKE_LIBRARY_OUTPUT_DIRECTORY=${CMAKE_BINARY_DIR}/runtime/xshader"
                   "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${CMAKE_BINARY_DIR}/runtime/xshader"
        BUILD_ALWAYS ON
        INSTALL_COMMAND ""
        BUILD_BYPRODUCTS "${HARNESS_XSHADER_DLL}")
    set(HARNESS_HAVE_XSHADER_DLL ON PARENT_SCOPE)
else()
    message(STATUS "MinGW-w64 dxil-spirv build not found: xshader.dll skipped")
endif()

add_executable(rdna-coverage "${CMAKE_SOURCE_DIR}/tools/rdna-coverage/main.cpp")
target_link_libraries(rdna-coverage PRIVATE shader_rdna harness_options)
add_executable(rdna-stage-coverage "${CMAKE_SOURCE_DIR}/tools/rdna-stage-coverage/main.cpp")
target_link_libraries(rdna-stage-coverage PRIVATE shader_rdna harness_options)
add_executable(rdna-compute-census "${CMAKE_SOURCE_DIR}/tools/rdna-compute-census/main.cpp")
target_link_libraries(rdna-compute-census PRIVATE shader_rdna harness_options)
