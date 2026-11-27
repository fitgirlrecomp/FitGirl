# E3b: GPU read bandwidth, latency and synchronization cost by memory placement
# (docs/experiments/E3b-gpu-read-bandwidth.md).
find_package(volk CONFIG REQUIRED)
find_program(HARNESS_GLSLANG glslangValidator REQUIRED)
find_program(HARNESS_SPIRV_VAL spirv-val REQUIRED)

set(_spv_headers)
foreach(s seq rand chase empty)
    set(out "${CMAKE_CURRENT_BINARY_DIR}/spv/${s}.h")
    add_custom_command(
        OUTPUT "${out}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/spv"
        COMMAND "${HARNESS_GLSLANG}" -V --target-env vulkan1.3 -o "${CMAKE_CURRENT_BINARY_DIR}/spv/${s}.spv"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.comp"
        COMMAND "${HARNESS_SPIRV_VAL}" --target-env vulkan1.3 "${CMAKE_CURRENT_BINARY_DIR}/spv/${s}.spv"
        COMMAND "${HARNESS_GLSLANG}" -V --target-env vulkan1.3 --vn spv_${s} -o "${out}"
                "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.comp"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${s}.comp"
        COMMENT "SPIR-V ${s}.comp (validated)"
        VERBATIM)
    list(APPEND _spv_headers "${out}")
endforeach()
add_custom_target(memread_shaders DEPENDS ${_spv_headers})

# Source digest baked into the binary: each record names the exact benchmark source even when
# the tree is dirty (git commit + dirty alone cannot). CMake re-runs when any file changes.
set(_memread_sources main.cpp shaders/seq.comp shaders/rand.comp shaders/chase.comp shaders/empty.comp)
set(_memread_digest "")
foreach(f IN LISTS _memread_sources)
    file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/${f}" h)
    string(APPEND _memread_digest "${f}=${h} ")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${f}")
endforeach()

add_executable(memread-bench main.cpp)
target_compile_definitions(memread-bench PRIVATE "MEMREAD_SOURCE_SHA256=\"${_memread_digest}\"")
add_dependencies(memread-bench memread_shaders)
target_include_directories(memread-bench PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/spv")
target_link_libraries(memread-bench PRIVATE harness_common harness_options volk::volk)
