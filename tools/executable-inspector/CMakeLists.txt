# inspector_core: JSON inventory of a parsed PE image (unit-tested on PE fixtures).
add_library(inspector_core STATIC inventory.cpp)
target_include_directories(inspector_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(inspector_core PUBLIC harness_loader harness_common PRIVATE harness_options)

add_executable(executable-inspector main.cpp)
target_link_libraries(executable-inspector PRIVATE inspector_core harness_loader harness_common
                      harness_options)
