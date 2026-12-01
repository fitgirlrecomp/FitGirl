# d3d12_xs.dll, the console's Direct3D 12 (see src/d3d12_xs.cpp).   runtime/d3d12_xs/d3d12_xs.dll
# Rect list emulation geometry shaders (GLSL -> SPIR-V words in a generated header), one per count
# of vertex outputs (1..8).
find_program(HARNESS_GLSLANG_RT glslangValidator REQUIRED)
set(_d3_gen "${CMAKE_BINARY_DIR}/runtime/d3d12_xs-gen")
set(_gs_headers)
foreach(np RANGE 1 8)
    add_custom_command(OUTPUT "${_d3_gen}/rect_list_geom_${np}.h"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_d3_gen}"
        COMMAND "${HARNESS_GLSLANG_RT}" -V --target-env vulkan1.3 -DNP=${np} --vn rect_list_geom_${np}
                -o "${_d3_gen}/rect_list_geom_${np}.h" "${CMAKE_CURRENT_SOURCE_DIR}/rect_list.geom"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/rect_list.geom" VERBATIM)
    list(APPEND _gs_headers "${_d3_gen}/rect_list_geom_${np}.h")
endforeach()
# The detile pass of textures in the console's tiled layout (graphics.cpp, rt/texture_swizzle.hpp).
add_custom_command(OUTPUT "${_d3_gen}/detile_comp.h"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_d3_gen}"
    COMMAND "${HARNESS_GLSLANG_RT}" -V --target-env vulkan1.3 --vn detile_comp
            -o "${_d3_gen}/detile_comp.h" "${CMAKE_CURRENT_SOURCE_DIR}/detile.comp"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/detile.comp" VERBATIM)
list(APPEND _gs_headers "${_d3_gen}/detile_comp.h")
# Every shared runtime header and every header of this module: the PE build is a custom command,
# so header dependencies are listed, not scanned (a missing one left the DLL stale, 2026-11-30).
file(GLOB _d3_headers CONFIGURE_DEPENDS "${HARNESS_RUNTIME_COMMON}/include/rt/*.hpp"
     "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h")
set(_d3_args
                    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics_stream.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/graphics.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/presentation.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/bindings.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/recording.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/d3d12_xs.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/vk_backend.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/fence.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/allocator.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/commandlist.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/rdna_draw.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/resource.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/crash_diag.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/descriptor_heap.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/stats.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/queue.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/views.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/allocation.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/rootsig.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/pipeline.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/query.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/command_signature.cpp"
                            "${HARNESS_RUNTIME_COMMON}/src/com.cpp"
                    INCLUDES "${HARNESS_RUNTIME_VK_INCLUDE}" "${CMAKE_BINARY_DIR}/runtime/d3d12_xs-gen" "${CMAKE_SOURCE_DIR}/libs/shader/include"
                    DEPENDS ${_gs_headers} ${_d3_headers} "${CMAKE_SOURCE_DIR}/libs/shader/include/shader/rdna_compute_regs.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/spirv_stage.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/include/xruntime_memory.h" "${CMAKE_CURRENT_SOURCE_DIR}/include/xruntime_graphics.h" "${CMAKE_CURRENT_SOURCE_DIR}/src/recording.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/vk_backend.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/objects.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/stats.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/dxgi_formats.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/texture_layout.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/com.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/guid.hpp"
                    DEF "${CMAKE_CURRENT_SOURCE_DIR}/d3d12_xs.def")
harness_runtime_dll(d3d12_xs d3d12_xs ${_d3_args})
# Negative control for the validation-layer test: records a barrier into a closed list.
harness_runtime_dll(d3d12_xs d3d12_xs-fault ${_d3_args} DEFINES -DD3D_FAULT_BARRIER_ON_CLOSED_LIST)
add_custom_target(d3d12_xs_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/d3d12_xs/d3d12_xs.dll"
                  "${CMAKE_BINARY_DIR}/runtime/d3d12_xs-fault/d3d12_xs.dll")
add_dependencies(d3d12_xs_dll runtime_import_libs)
