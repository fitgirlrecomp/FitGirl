# GPU execution of the RDNA2 -> SPIR-V translator against the CPU interpreter (main.cpp).
# Needs llvm-mc-19 / llvm-objcopy-19 (assembling the programs) and a GPU with subgroup size 32.
find_package(volk CONFIG REQUIRED)
add_executable(rdna-exec main.cpp)
target_link_libraries(rdna-exec PRIVATE shader_rdna harness_common harness_options volk::volk)
foreach(prog IN ITEMS exec_mask loads_floats global_multi pkrtz tbuffer_formats)
    add_test(NAME gpu_rdna_${prog}
             COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/${prog}.s")
    # Negative control: a one-bit change of the reference must be detected.
    add_test(NAME gpu_rdna_${prog}_control_fails
             COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/${prog}.s" --fault)
    set_tests_properties(gpu_rdna_${prog}_control_fails PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(gpu_rdna_${prog} gpu_rdna_${prog}_control_fails PROPERTIES
                         SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu
                         ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
endforeach()
# wave64 as two logical lanes per invocation (32-wide subgroup).
add_test(NAME gpu_rdna_wave64 COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/wave64.s" --wave64)
add_test(NAME gpu_rdna_wave64_control_fails
         COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/wave64.s" --wave64 --fault)
set_tests_properties(gpu_rdna_wave64_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_wave64 gpu_rdna_wave64_control_fails PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120
                     RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
# The title's compute ABI (decoded from its pipeline metadata) with a synthetic image kernel.
add_test(NAME gpu_rdna_image_kernel
         COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/image_kernel.s" --image-kernel)
add_test(NAME gpu_rdna_image_kernel_control_fails
         COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/image_kernel.s" --image-kernel --fault)
set_tests_properties(gpu_rdna_image_kernel_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_image_kernel gpu_rdna_image_kernel_control_fails PROPERTIES SKIP_RETURN_CODE 77
                     TIMEOUT 120 RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
# A complete program of the title (RDNA2 code dumped by a boot; outside the repository), on
# synthetic linear images: GPU == interpreter == closed form.
if(HARNESS_RDNA_CORPUS_DIR AND EXISTS "${HARNESS_RDNA_CORPUS_DIR}/isa-code-330123ace2179b12.bin")
    add_test(NAME gpu_rdna_title_image_kernel
             COMMAND $<TARGET_FILE:rdna-exec> "${HARNESS_RDNA_CORPUS_DIR}/isa-code-330123ace2179b12.bin" --image-kernel)
    set_tests_properties(gpu_rdna_title_image_kernel PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu
                         ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
endif()
# Guest virtual address translation through the d3d12_xs page table (rt::VaTable): swapped
# neighbour pages, an aliased page, a page boundary, an address >= 2^40 and an unmapped one;
# GPU == interpreter (CPU table) == closed form. Control: a perturbed reference.
add_test(NAME gpu_rdna_va_guest COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/va_guest.s" --va)
add_test(NAME gpu_rdna_va_guest_control_fails
         COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/va_guest.s" --va --fault)
set_tests_properties(gpu_rdna_va_guest_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_va_guest gpu_rdna_va_guest_control_fails PROPERTIES SKIP_RETURN_CODE 77
                     TIMEOUT 120 RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
# Frequent title VALU ops: exact ones (NaN payloads unspecified), transcendental ones within Vulkan's
# precision (rcp 2.5 ULP, sqrt 3, exp2 3 + 2|x| with |x| < 9, log2 2^-21 absolute near 1; sin / cos
# 2^-11 absolute); special values exact. Controls: a perturbed reference outside the tolerance.
set(_rx_props SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu ENVIRONMENT "VK_LOADER_LAYERS_ENABLE=*validation*")
add_test(NAME gpu_rdna_alu_exact COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/alu_exact.s" --float-inputs --nan-any)
add_test(NAME gpu_rdna_alu_exact_control_fails COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/alu_exact.s" --float-inputs --nan-any --fault)
add_test(NAME gpu_rdna_transcendental COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/transcendental.s" --float-inputs --nan-any --tolerance-ulp 24 --tolerance-abs 4.8e-7)
add_test(NAME gpu_rdna_transcendental_control_fails COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/transcendental.s" --float-inputs --nan-any --tolerance-ulp 24 --tolerance-abs 4.8e-7 --fault)
add_test(NAME gpu_rdna_trig COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/trig.s" --float-inputs --nan-any --tolerance-abs 4.9e-4)
add_test(NAME gpu_rdna_trig_control_fails COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/trig.s" --float-inputs --nan-any --tolerance-abs 4.9e-4 --fault)
set_tests_properties(gpu_rdna_alu_exact_control_fails gpu_rdna_transcendental_control_fails gpu_rdna_trig_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_alu_exact gpu_rdna_alu_exact_control_fails gpu_rdna_transcendental gpu_rdna_transcendental_control_fails gpu_rdna_trig gpu_rdna_trig_control_fails PROPERTIES ${_rx_props})
# Compute workgroups (wave32 and wave64): LDS (ds_*), s_barrier between waves, a partial last wave
# (80 threads), 3D local ids, two workgroups, the thread-group word. GPU == interpreter
# (run_workgroup) == closed form. Controls: a perturbed reference; the GPU translation with too
# little LDS; the GPU translation rounded up to whole waves (the missing lanes run).
foreach(w IN ITEMS 32 64)
    set(_wave "")
    if(w EQUAL 64)
        set(_wave "--wave64")
    endif()
    set(_args "${CMAKE_CURRENT_SOURCE_DIR}/lds_w${w}.s" ${_wave} --groups 2,1,1 --lds 1024 --tg-size)
    add_test(NAME gpu_rdna_lds_w${w} COMMAND $<TARGET_FILE:rdna-exec> ${_args} --compute 8,5,2 --closed-form-lds)
    add_test(NAME gpu_rdna_lds_w${w}_control_fails
             COMMAND $<TARGET_FILE:rdna-exec> ${_args} --compute 8,5,2 --closed-form-lds --fault)
    add_test(NAME gpu_rdna_lds_w${w}_control_lds_small_fails
             COMMAND $<TARGET_FILE:rdna-exec> ${_args} --compute 8,5,2 --mutate lds-small)
    add_test(NAME gpu_rdna_lds_w${w}_control_whole_waves_fails
             COMMAND $<TARGET_FILE:rdna-exec> ${_args} --compute 80,1,1 --mutate whole-waves)
    set_tests_properties(gpu_rdna_lds_w${w}_control_fails gpu_rdna_lds_w${w}_control_lds_small_fails
                         gpu_rdna_lds_w${w}_control_whole_waves_fails PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(gpu_rdna_lds_w${w} gpu_rdna_lds_w${w}_control_fails
                         gpu_rdna_lds_w${w}_control_lds_small_fails gpu_rdna_lds_w${w}_control_whole_waves_fails
                         PROPERTIES ${_rx_props})
endforeach()
# 3D and 2D array image_load / image_store on linear images (image3d.s, wave32 and wave64 with a
# partial wave of 48 threads): slice addressing, a load past the depth (zeros), a store past the
# layers (dropped), dmask. GPU == interpreter == closed form; control: a perturbed reference.
foreach(w IN ITEMS 32 64)
    set(_wave "")
    if(w EQUAL 64)
        set(_wave "--wave64")
    endif()
    set(_args "${CMAKE_CURRENT_SOURCE_DIR}/image3d.s" ${_wave} --compute 8,6,1 --groups 1,1,5 --images3d)
    add_test(NAME gpu_rdna_image3d_w${w} COMMAND $<TARGET_FILE:rdna-exec> ${_args})
    add_test(NAME gpu_rdna_image3d_w${w}_control_fails COMMAND $<TARGET_FILE:rdna-exec> ${_args} --fault)
    set_tests_properties(gpu_rdna_image3d_w${w}_control_fails PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(gpu_rdna_image3d_w${w} gpu_rdna_image3d_w${w}_control_fails PROPERTIES ${_rx_props})
endforeach()
# image_sample_l / image_sample_lz on a 3D texture in compute (sample3d.s): the harness binds the
# pair as the runtime would (evaluate -> describe_texture / describe_sampler -> a 3D image view
# and sampler at set 0 bindings 0 / 1). Point at texel centres: GPU == interpreter == closed form
# (exact); trilinear between texels: GPU == interpreter within 0.01 (GPU filter weights are fixed
# point). Controls: a perturbed reference.
foreach(w IN ITEMS 32 64)
    set(_wave "")
    if(w EQUAL 64)
        set(_wave "--wave64")
    endif()
    set(_args "${CMAKE_CURRENT_SOURCE_DIR}/sample3d.s" ${_wave} --compute 8,6,1 --groups 1,1,5)
    add_test(NAME gpu_rdna_sample3d_point_w${w} COMMAND $<TARGET_FILE:rdna-exec> ${_args} --texture3d point)
    add_test(NAME gpu_rdna_sample3d_point_w${w}_control_fails
             COMMAND $<TARGET_FILE:rdna-exec> ${_args} --texture3d point --fault)
    add_test(NAME gpu_rdna_sample3d_linear_w${w}
             COMMAND $<TARGET_FILE:rdna-exec> ${_args} --texture3d linear --tolerance-abs 0.01)
    add_test(NAME gpu_rdna_sample3d_linear_w${w}_control_fails
             COMMAND $<TARGET_FILE:rdna-exec> ${_args} --texture3d linear --tolerance-abs 0.01 --fault)
    set_tests_properties(gpu_rdna_sample3d_point_w${w}_control_fails gpu_rdna_sample3d_linear_w${w}_control_fails
                         PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(gpu_rdna_sample3d_point_w${w} gpu_rdna_sample3d_point_w${w}_control_fails
                         gpu_rdna_sample3d_linear_w${w} gpu_rdna_sample3d_linear_w${w}_control_fails
                         PROPERTIES ${_rx_props})
endforeach()
# Batch-1 instructions of the title compute census (alu_batch1.s, alu_batch1_w64.s): GPU ==
# interpreter (exact; NaN payloads unspecified); hand-computed values in test_rdna_batch1.cpp.
foreach(v IN ITEMS alu_batch1 alu_batch1_w64)
    set(_wave "")
    if(v STREQUAL "alu_batch1_w64")
        set(_wave "--wave64")
    endif()
    set(_args "${CMAKE_CURRENT_SOURCE_DIR}/${v}.s" ${_wave} --float-inputs --nan-any --bytes 16384)
    add_test(NAME gpu_rdna_${v} COMMAND $<TARGET_FILE:rdna-exec> ${_args})
    add_test(NAME gpu_rdna_${v}_control_fails COMMAND $<TARGET_FILE:rdna-exec> ${_args} --fault)
    set_tests_properties(gpu_rdna_${v}_control_fails PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(gpu_rdna_${v} gpu_rdna_${v}_control_fails PROPERTIES ${_rx_props})
endforeach()
# DPP16 as the title's graphics programs use it (dpp.s, dpp_w64.s: quad_perm, row_mirror,
# row_half_mirror, FI, f32 neg / abs, VOPC): GPU == interpreter (exact; NaN payloads unspecified);
# hand-computed lane sources in test_rdna_interp.cpp.
foreach(v IN ITEMS dpp dpp_w64)
    set(_wave "")
    if(v STREQUAL "dpp_w64")
        set(_wave "--wave64")
    endif()
    set(_args "${CMAKE_CURRENT_SOURCE_DIR}/${v}.s" ${_wave} --float-inputs --nan-any --bytes 16384)
    add_test(NAME gpu_rdna_${v} COMMAND $<TARGET_FILE:rdna-exec> ${_args})
    add_test(NAME gpu_rdna_${v}_control_fails COMMAND $<TARGET_FILE:rdna-exec> ${_args} --fault)
    set_tests_properties(gpu_rdna_${v}_control_fails PROPERTIES WILL_FAIL TRUE)
    set_tests_properties(gpu_rdna_${v} gpu_rdna_${v}_control_fails PROPERTIES ${_rx_props})
endforeach()
# buffer_load_format_* / buffer_store_format_* with the V#'s format (buffer_format.s): GPU ==
# interpreter; hand-computed values in test_rdna_batch1.cpp. Control: a perturbed reference.
add_test(NAME gpu_rdna_buffer_format
         COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/buffer_format.s" --bytes 16384 --nan-any)
add_test(NAME gpu_rdna_buffer_format_control_fails
         COMMAND $<TARGET_FILE:rdna-exec> "${CMAKE_CURRENT_SOURCE_DIR}/buffer_format.s" --bytes 16384 --nan-any --fault)
set_tests_properties(gpu_rdna_buffer_format_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_buffer_format gpu_rdna_buffer_format_control_fails PROPERTIES ${_rx_props})
# RDNA2 compute at Dispatch through d3d12_xs (RAI-14, D3D12XS_RDNA_COMPUTE=1): title-ABI kernels
# (dispatch_w32.s / dispatch_w64.s: LDS, s_barrier, a partial last wave, the thread-group word, a
# V# in, a V# out, a linear T# image_store) as console slot 67 pipelines, their descriptor table
# a descriptor-table root argument in a title-address heap. dispatch-oracle runs them through the
# interpreter (and checks the closed form) at build time; the PE fixture compares the GPU's words
# with the interpreter's exactly, and checks refusals (no table, zero UAV bytes without a null
# view, a tiled T#) and a null UAV view. Variants: flag off (every dispatch refused), control (a
# perturbed oracle: must fail).
add_executable(dispatch-oracle dispatch_oracle.cpp)
target_link_libraries(dispatch-oracle PRIVATE shader_rdna harness_options)
find_program(HARNESS_LLVM_MC NAMES llvm-mc-19 llvm-mc)
find_program(HARNESS_LLVM_OBJCOPY NAMES llvm-objcopy-19 llvm-objcopy)
if(HARNESS_LLVM_MC AND HARNESS_LLVM_OBJCOPY AND HARNESS_HAVE_XSHADER_DLL AND _rt_cc AND _d3_dll)
    set(_dp_out "${CMAKE_BINARY_DIR}/fixtures/runtime/d3d12_xs-rdna-dispatch")
    foreach(w IN ITEMS 32 64)
        add_custom_command(OUTPUT "${_dp_out}/dispatch_w${w}.bin"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_dp_out}"
            COMMAND "${HARNESS_LLVM_MC}" -triple=amdgcn -mcpu=gfx1030 -mattr=+wavefrontsize${w} -filetype=obj
                    "${CMAKE_CURRENT_SOURCE_DIR}/dispatch_w${w}.s" -o "${_dp_out}/dispatch_w${w}.o"
            COMMAND "${HARNESS_LLVM_OBJCOPY}" -O binary --only-section=.text "${_dp_out}/dispatch_w${w}.o"
                    "${_dp_out}/dispatch_w${w}.bin"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dispatch_w${w}.s" VERBATIM)
    endforeach()
    add_custom_command(OUTPUT "${_dp_out}/dispatch_oracle.h"
        COMMAND $<TARGET_FILE:dispatch-oracle> "${_dp_out}/dispatch_oracle.h"
                dispatch_w32 "${_dp_out}/dispatch_w32.bin" dispatch_w64 "${_dp_out}/dispatch_w64.bin" --wave64
        DEPENDS dispatch-oracle "${_dp_out}/dispatch_w32.bin" "${_dp_out}/dispatch_w64.bin" VERBATIM)
    set(_dp_outputs)
    foreach(variant test flag_off control)
        set(_dp_flags)
        set(_dp_verdict 0)
        if(variant STREQUAL "flag_off")
            set(_dp_flags -DDISPATCH_FLAG_OFF)
        elseif(variant STREQUAL "control")
            set(_dp_flags -DDISPATCH_CONTROL)
            set(_dp_verdict fail-verdict)
        endif()
        add_custom_command(OUTPUT "${_dp_out}/dispatch_${variant}.exe"
            COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_dp_out}/d3d12_xs.dll"
            COMMAND "${CMAKE_COMMAND}" -E copy "${HARNESS_XSHADER_DLL}" "${_dp_out}/xshader.dll"
            COMMAND ${_rt_cc} ${_dp_flags} -I "${_dp_out}" -o "${_dp_out}/dispatch_${variant}.exe"
                    "${CMAKE_CURRENT_SOURCE_DIR}/dispatch_test.c" "${_rt_out}/kernel32.lib" -Wl,/entry:start
                    -Wl,/subsystem:console
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dispatch_test.c" "${_dp_out}/dispatch_oracle.h"
                    "${_rt_src}/tls/common.h" "${_rt_out}/kernel32.lib" "${_d3_dll}" "${HARNESS_XSHADER_DLL}"
                    xshader_pe VERBATIM)
        list(APPEND _dp_outputs "${_dp_out}/dispatch_${variant}.exe")
        add_test(NAME wine_d3d12_xs_rdna_dispatch_${variant} COMMAND "${_run_wine}" "${_wine_prefix}"
                 "${_dp_verdict}" - "${_dp_out}/dispatch_${variant}.exe")
        set_tests_properties(wine_d3d12_xs_rdna_dispatch_${variant} PROPERTIES SKIP_RETURN_CODE 77
            RESOURCE_LOCK wineprefix TIMEOUT 120 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    endforeach()
    add_custom_target(d3d12_xs_rdna_dispatch_fixture ALL DEPENDS ${_dp_outputs})
    add_dependencies(d3d12_xs_rdna_dispatch_fixture d3d12_xs_dll)
    if(_vkval)
        add_test(NAME wine_d3d12_xs_rdna_dispatch_validation COMMAND "${_vkval}" "${_wine_prefix}" clean
                 "${_dp_out}/dispatch_test.exe")
        set_tests_properties(wine_d3d12_xs_rdna_dispatch_validation PROPERTIES SKIP_RETURN_CODE 77
            RESOURCE_LOCK wineprefix TIMEOUT 300 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    endif()
endif()
# 16_16_16_16_FLOAT image_load / image_store (image_f16.s, RAI-14: the format of the title's 33^3
# grading LUT): f16 -> f32 exact, f32 -> f16 round to nearest even, zeros / infinities / NaN /
# denormals. GPU == interpreter (NaN payloads unspecified) == closed form (the compiler's
# _Float16); control: a perturbed reference.
set(_f16_args "${CMAKE_CURRENT_SOURCE_DIR}/image_f16.s" --image-f16 --float-inputs --nan-any)
add_test(NAME gpu_rdna_image_f16 COMMAND $<TARGET_FILE:rdna-exec> ${_f16_args})
add_test(NAME gpu_rdna_image_f16_control_fails COMMAND $<TARGET_FILE:rdna-exec> ${_f16_args} --fault)
set_tests_properties(gpu_rdna_image_f16_control_fails PROPERTIES WILL_FAIL TRUE)
set_tests_properties(gpu_rdna_image_f16 gpu_rdna_image_f16_control_fails PROPERTIES ${_rx_props})
