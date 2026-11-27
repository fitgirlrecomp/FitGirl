# Configure-time build description: build type, preset, flags, compiler.

string(TOUPPER "${CMAKE_BUILD_TYPE}" _bt_upper)
set(HARNESS_BUILD_TYPE "${CMAKE_BUILD_TYPE}")
set(HARNESS_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_bt_upper}}")
string(STRIP "${HARNESS_CXX_FLAGS}" HARNESS_CXX_FLAGS)
list(JOIN HARNESS_WARNING_FLAGS " " HARNESS_WARNING_FLAGS_STR)
set(HARNESS_CXX_COMPILER "${CMAKE_CXX_COMPILER}")
set(HARNESS_CXX_COMPILER_VERSION "${CMAKE_CXX_COMPILER_VERSION}")

configure_file("${CMAKE_SOURCE_DIR}/cmake/build_info.hpp.in"
               "${HARNESS_GENERATED_DIR}/harness/build_info.hpp" @ONLY)
