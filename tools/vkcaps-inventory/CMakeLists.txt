find_package(volk CONFIG REQUIRED)

add_executable(vkcaps-inventory main.cpp)
target_link_libraries(vkcaps-inventory PRIVATE harness_common harness_options volk::volk)
