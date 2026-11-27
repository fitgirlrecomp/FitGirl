# T4 null-descriptor check (ADR-0001): a compute shader reads through null and real descriptors.
find_package(volk CONFIG REQUIRED)
find_program(HARNESS_GLSLANG glslangValidator REQUIRED)
find_program(HARNESS_SPIRV_VAL spirv-val REQUIRED)

set(_spv "${CMAKE_CURRENT_BINARY_DIR}/spv")
add_custom_command(
    OUTPUT "${_spv}/null.h"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_spv}"
    COMMAND "${HARNESS_GLSLANG}" -V --target-env vulkan1.3 -o "${_spv}/null.spv"
            "${CMAKE_CURRENT_SOURCE_DIR}/null.comp"
    COMMAND "${HARNESS_SPIRV_VAL}" --target-env vulkan1.3 "${_spv}/null.spv"
    COMMAND "${HARNESS_GLSLANG}" -V --target-env vulkan1.3 --vn spv_null -o "${_spv}/null.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/null.comp"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/null.comp"
    COMMENT "SPIR-V null.comp (validated)"
    VERBATIM)
add_custom_target(null_descriptor_shaders DEPENDS "${_spv}/null.h")

add_executable(null-descriptor-check main.cpp)
add_dependencies(null-descriptor-check null_descriptor_shaders)
target_include_directories(null-descriptor-check PRIVATE "${_spv}")
target_link_libraries(null-descriptor-check PRIVATE harness_options volk::volk)

add_test(NAME gpu_null_descriptor
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run.sh" $<TARGET_FILE:null-descriptor-check>)
set_tests_properties(gpu_null_descriptor PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120 RESOURCE_LOCK gpu)
