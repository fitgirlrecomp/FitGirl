# T4 execution of translated console shaders (needs dxil-spirv and a shader corpus).
find_package(volk CONFIG REQUIRED)
add_executable(xbox-shader-exec main.cpp)
target_link_libraries(xbox-shader-exec PRIVATE shader_translate harness_options volk::volk)
if(HARNESS_SHADER_CORPUS_DIR)
    # PrefixSum64 (32 threads) and PrefixSum128 (64 threads) from XboxBvhBuilder.dll.
    add_test(NAME gpu_xbox_prefix_sum
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run.sh" $<TARGET_FILE:xbox-shader-exec>
                     "${HARNESS_SHADER_CORPUS_DIR}")
    set_tests_properties(gpu_xbox_prefix_sum PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu)
endif()
