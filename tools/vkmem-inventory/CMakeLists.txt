find_package(volk CONFIG REQUIRED)

add_executable(vkmem-inventory main.cpp)
target_link_libraries(vkmem-inventory PRIVATE harness_common harness_options volk::volk)
