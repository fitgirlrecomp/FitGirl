# xshader.dll: libs/shader built for Windows x64 with MinGW-w64 (cmake/toolchain-mingw-w64.cmake),
# exporting only the C ABI of include/shader/shader_c.h. Configured as a separate project by
# libs/shader/CMakeLists.txt (ExternalProject), because the main build uses the host compiler.
cmake_minimum_required(VERSION 3.28)
project(xshader LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(SHADER_SRC "" CACHE PATH "libs/shader directory")
set(DXIL_SPIRV_BUILD "" CACHE PATH "dxil-spirv MinGW build directory")
set(DXIL_SPIRV_SOURCE "" CACHE PATH "dxil-spirv source directory")

add_library(xshader SHARED
    "${SHADER_SRC}/src/c_api.cpp" "${SHADER_SRC}/src/container.cpp"
    "${SHADER_SRC}/src/dxil_frontend.cpp" "${SHADER_SRC}/src/translate.cpp"
    "${SHADER_SRC}/src/rdna_c_api.cpp" "${SHADER_SRC}/src/rdna/decode.cpp"
    "${SHADER_SRC}/src/rdna/interp.cpp" "${SHADER_SRC}/src/rdna/resource.cpp"
    "${SHADER_SRC}/src/rdna/translate.cpp")
set_target_properties(xshader PROPERTIES PREFIX "" OUTPUT_NAME xshader)
target_compile_definitions(xshader PRIVATE XSH_BUILD)
target_include_directories(xshader PRIVATE "${SHADER_SRC}/include")
target_include_directories(xshader SYSTEM PRIVATE "${DXIL_SPIRV_SOURCE}")
set(_b "${DXIL_SPIRV_BUILD}")
target_link_libraries(xshader PRIVATE
    -Wl,--start-group
    "${_b}/libdxil-spirv-c-static.a" "${_b}/libdxil-converter.a" "${_b}/libspirv-module.a"
    "${_b}/bc/libllvm-bc.a" "${_b}/third_party/libglslang-spirv-builder.a"
    "${_b}/third_party/libbc-decoder.a" "${_b}/third_party/libdxbc-spirv.a"
    "${_b}/libdxil-utils.a" "${_b}/libdxil-debug.a"
    -Wl,--end-group
    # Self-contained: no libstdc++/libgcc/winpthread DLLs next to the title.
    -static -static-libgcc -static-libstdc++
    # Export the C ABI only (dllexport), nothing from the static libraries.
    -Wl,--exclude-all-symbols -s)
