# Interface target carrying warning flags and per-config definitions.
# Link it PRIVATE into every first-party target.

add_library(harness_options INTERFACE)

set(HARNESS_WARNING_FLAGS
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wold-style-cast
    -Wnon-virtual-dtor
    -Wnull-dereference
    -Wformat=2
    -Wimplicit-fallthrough)

if(HARNESS_WERROR)
    list(APPEND HARNESS_WARNING_FLAGS -Werror)
endif()

target_compile_options(harness_options INTERFACE ${HARNESS_WARNING_FLAGS})

# libstdc++ bounds/precondition checks in the non-release configs.
target_compile_definitions(harness_options INTERFACE
    $<$<CONFIG:Debug,RelWithAsserts>:_GLIBCXX_ASSERTIONS>)
