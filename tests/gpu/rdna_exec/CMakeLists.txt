# GPU execution of the RDNA2 -> SPIR-V translator against the CPU interpreter (main.cpp).
# Needs llvm-mc-19 / llvm-objcopy-19 (assembling the programs) and a GPU with subgroup size 32.
find_package(volk CONFIG REQUIRED)
add_executable(rdna-exec main.cpp)
target_link_libraries(rdna-exec PRIVATE shader_rdna harness_common harness_options volk::volk)
foreach(prog IN ITEMS exec_mask loads_floats)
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
