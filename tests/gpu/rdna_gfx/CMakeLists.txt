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
# Texture sampling through the binding contract (StageInterface::textures, describe_texture /
# describe_sampler) against the reference executing the program's own descriptor loads.
set(_props SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
add_test(NAME gpu_rdna_gfx_sample_point COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/sample_uv.s" --texture point)
add_test(NAME gpu_rdna_gfx_sample_swizzle
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/sample_uv.s" --texture point --swizzle)
add_test(NAME gpu_rdna_gfx_sample_linear
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/sample_uv.s" --texture linear --tolerance 1)
add_test(NAME gpu_rdna_gfx_sample_point_control_fails
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/sample_uv.s" --texture point --fault)
add_test(NAME gpu_rdna_gfx_sample_program_control_fails
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/sample_vu.s" --texture point
                 --reference-ps "${_g}/sample_uv.s")
set_tests_properties(gpu_rdna_gfx_sample_point_control_fails gpu_rdna_gfx_sample_program_control_fails
                     PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_gfx_sample_point gpu_rdna_gfx_sample_swizzle gpu_rdna_gfx_sample_linear
                     gpu_rdna_gfx_sample_point_control_fails gpu_rdna_gfx_sample_program_control_fails
                     PROPERTIES ${_props})
# Sampler descriptor built from literals in the code (the title's PS 07f5b2af54903c40 shape):
# the binding is `literal`; the GPU result must equal the reference that runs the code's own moves.
add_test(NAME gpu_rdna_gfx_sample_literal_sampler
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/sample_uv_literal.s" --texture point)
add_test(NAME gpu_rdna_gfx_sample_literal_sampler_control_fails
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/sample_uv_literal.s" --texture point --fault)
set_tests_properties(gpu_rdna_gfx_sample_literal_sampler_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_gfx_sample_literal_sampler gpu_rdna_gfx_sample_literal_sampler_control_fails
                     PROPERTIES ${_props})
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
# The title's sampling pixel shader 2019f2ef2d6da607 (corpus) with the synthetic VS.
if(HARNESS_RDNA_CORPUS_DIR AND EXISTS "${HARNESS_RDNA_CORPUS_DIR}/isa-code-2019f2ef2d6da607.bin")
    add_test(NAME gpu_rdna_gfx_title_sample_point
             COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s"
                     "${HARNESS_RDNA_CORPUS_DIR}/isa-code-2019f2ef2d6da607.bin" --texture point)
    add_test(NAME gpu_rdna_gfx_title_sample_linear
             COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s"
                     "${HARNESS_RDNA_CORPUS_DIR}/isa-code-2019f2ef2d6da607.bin" --texture linear --tolerance 1)
    set_tests_properties(gpu_rdna_gfx_title_sample_point gpu_rdna_gfx_title_sample_linear PROPERTIES ${_props})
endif()
# VOP3P v_fma_mix color packing: GPU = interpreter (which is checked against the compiler's own
# float -> _Float16 conversion in test_rdna_interp), within 1 per channel (interpolation).
# Control: the GPU runs a program with one operand's sign flipped against the unflipped reference.
add_test(NAME gpu_rdna_gfx_fma_mix
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/mix_color.s" --interp)
add_test(NAME gpu_rdna_gfx_fma_mix_control_fails
         COMMAND $<TARGET_FILE:rdna-gfx> "${_g}/transform_params.s" "${_g}/mix_color_flipped.s" --interp
                 --reference-ps "${_g}/mix_color.s")
set_tests_properties(gpu_rdna_gfx_fma_mix_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_gfx_fma_mix gpu_rdna_gfx_fma_mix_control_fails PROPERTIES ${_props})
