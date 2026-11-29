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
