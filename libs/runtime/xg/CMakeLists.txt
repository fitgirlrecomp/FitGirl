# xg_xs.dll, the console's texture layout library (see src/xg.cpp).   runtime/xg/xg_xs.dll
harness_runtime_dll(xg_xs xg
                    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/xg.cpp" "${HARNESS_RUNTIME_COMMON}/src/com.cpp"
                    DEPENDS "${HARNESS_RUNTIME_COMMON}/include/rt/texture_layout.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/dxgi_formats.hpp"
                    DEF "${CMAKE_CURRENT_SOURCE_DIR}/xg_xs.def")
add_custom_target(xg_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/xg/xg_xs.dll")
add_dependencies(xg_dll runtime_import_libs)
