add_library(harness_common STATIC
    src/json.cpp
    src/sysfs.cpp
    src/stats.cpp
    src/process.cpp
    src/pcie_link.cpp
    src/env.cpp
    src/record.cpp)

target_include_directories(harness_common
    PUBLIC include
    PRIVATE "${HARNESS_GENERATED_DIR}")
target_link_libraries(harness_common PRIVATE harness_options)
add_dependencies(harness_common harness_git_info)
