# xapu.dll (see src/xapu.cpp).   runtime/xapu/xapu.dll   target xapu_dll
set(_x "${CMAKE_CURRENT_SOURCE_DIR}")
harness_runtime_dll(xapu xapu SOURCES "${_x}/src/xapu.cpp" DEF "${_x}/xapu.def")
add_custom_target(xapu_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/xapu/xapu.dll")
add_dependencies(xapu_dll runtime_import_libs)
