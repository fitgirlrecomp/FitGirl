# topology_core: sysfs reading, derivation and hypotheses (unit-tested on fixtures).
add_library(topology_core STATIC topology.cpp)
target_include_directories(topology_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(topology_core PUBLIC harness_common PRIVATE harness_options)

add_executable(topology main.cpp)
target_link_libraries(topology PRIVATE topology_core harness_common harness_options)
