# GPU execution of RDNA2 vertex + pixel shaders against an independent CPU reference (main.cpp).
find_package(volk CONFIG REQUIRED)
add_executable(rdna-gfx main.cpp)
target_link_libraries(rdna-gfx PRIVATE shader_rdna harness_common harness_options volk::volk)
set(_g "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME gpu_rdna_gfx_transform_flat COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform.s" "${_g}/flat_green.s")
add_test(NAME gpu_rdna_gfx_transform_flat_control_fails
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform.s" "${_g}/flat_green.s" --fault)
set_tests_properties(gpu_rdna_gfx_transform_flat_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_gfx_transform_flat gpu_rdna_gfx_transform_flat_control_fails PROPERTIES
                     SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
# Interpolation: PARAM0 (u, v) interpolated to color; reference within 1 per channel. Control:
# the GPU runs the components swapped against the unswapped reference.
add_test(NAME gpu_rdna_gfx_interpolation
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/interp_uv.s" --interp)
add_test(NAME gpu_rdna_gfx_interpolation_control_fails
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/interp_vu.s" --interp
                 --reference-ps "${_g}/interp_uv.s")
set_tests_properties(gpu_rdna_gfx_interpolation_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_gfx_interpolation gpu_rdna_gfx_interpolation_control_fails PROPERTIES
                     SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
# A complete graphics pipeline of the title (VS 8a1482bab36fec1a + PS 91ac688cba7bff8c, RDNA2
# code dumped by a boot; outside the repository) against the CPU reference.
if(HARNESS_RDNA_CORPUS_DIR AND EXISTS "${HARNESS_RDNA_CORPUS_DIR}/isa-code-8a1482bab36fec1a.bin"
   AND EXISTS "${HARNESS_RDNA_CORPUS_DIR}/isa-code-91ac688cba7bff8c.bin")
    add_test(NAME gpu_rdna_gfx_title_pipeline
             COMMAND $<TARGET_FILE:rdna-gfx> "${HARNESS_RDNA_CORPUS_DIR}/isa-code-8a1482bab36fec1a.bin"
                     "${HARNESS_RDNA_CORPUS_DIR}/isa-code-91ac688cba7bff8c.bin")
    set_tests_properties(gpu_rdna_gfx_title_pipeline PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu
                         ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
endif()
