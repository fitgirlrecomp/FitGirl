# harness_loader: PE32+ image inspection (parsing only; nothing is mapped for execution yet).
add_library(harness_loader STATIC
    src/pe.cpp
    src/mapped_file.cpp)

target_include_directories(harness_loader PUBLIC include)
target_link_libraries(harness_loader PUBLIC harness_common PRIVATE harness_options)
