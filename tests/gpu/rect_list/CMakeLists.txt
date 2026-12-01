# Rect list emulation (libs/runtime/d3d12_xs/rect_list.geom) on the GPU against an analytic reference.
find_package(volk CONFIG REQUIRED)
find_program(HARNESS_GLSLANG_TEST glslangValidator)
if(HARNESS_GLSLANG_TEST)
    set(_rg "${CMAKE_CURRENT_BINARY_DIR}")
    set(_rs "${CMAKE_SOURCE_DIR}/libs/runtime/d3d12_xs")
    add_custom_command(OUTPUT "${_rg}/rect_gs.h" "${_rg}/rect_vs.h" "${_rg}/rect_fs.h" "${_rg}/rect_flat_fs.h"
        COMMAND "${HARNESS_GLSLANG_TEST}" -V --target-env vulkan1.3 -DNP=2 --vn rect_gs -o "${_rg}/rect_gs.h" "${_rs}/rect_list.geom"
        COMMAND "${HARNESS_GLSLANG_TEST}" -V --target-env vulkan1.3 --vn rect_vs -o "${_rg}/rect_vs.h" "${CMAKE_CURRENT_SOURCE_DIR}/rect.vert"
        COMMAND "${HARNESS_GLSLANG_TEST}" -V --target-env vulkan1.3 --vn rect_fs -o "${_rg}/rect_fs.h" "${CMAKE_CURRENT_SOURCE_DIR}/rect.frag"
        COMMAND "${HARNESS_GLSLANG_TEST}" -V --target-env vulkan1.3 --vn rect_flat_fs -o "${_rg}/rect_flat_fs.h" "${CMAKE_CURRENT_SOURCE_DIR}/rect_flat.frag"
        DEPENDS "${_rs}/rect_list.geom" rect.vert rect.frag rect_flat.frag VERBATIM)
    add_executable(rect-list main.cpp "${_rg}/rect_gs.h" "${_rg}/rect_vs.h" "${_rg}/rect_fs.h" "${_rg}/rect_flat_fs.h")
    target_include_directories(rect-list PRIVATE "${_rg}")
    target_link_libraries(rect-list PRIVATE harness_options volk::volk)
    set(_p SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
    add_test(NAME gpu_rect_list COMMAND rect-list)
    # Flat inputs (location 1 and its copy at 17) must be v0's values over the whole rectangle.
    add_test(NAME gpu_rect_list_flat COMMAND rect-list --flat)
    # Controls: a perturbed expectation, and the same draw without the geometry shader (the fourth
    # corner is then missing): both must fail the comparison.
    add_test(NAME gpu_rect_list_control_fault COMMAND rect-list --fault)
    add_test(NAME gpu_rect_list_control_no_gs COMMAND rect-list --no-gs)
    add_test(NAME gpu_rect_list_flat_control_fault COMMAND rect-list --flat --fault)
    set_tests_properties(gpu_rect_list_control_fault gpu_rect_list_control_no_gs gpu_rect_list_flat_control_fault
                         PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(gpu_rect_list gpu_rect_list_flat gpu_rect_list_control_fault gpu_rect_list_control_no_gs
                         gpu_rect_list_flat_control_fault PROPERTIES ${_p})
endif()
