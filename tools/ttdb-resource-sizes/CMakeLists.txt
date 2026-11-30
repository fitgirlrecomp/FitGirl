# ttdb-resource-sizes: this layer's texture sizes against the title's ttdb packs (main.cpp).
add_executable(ttdb-resource-sizes main.cpp)
target_link_libraries(ttdb-resource-sizes PRIVATE runtime_common_headers harness_options)
