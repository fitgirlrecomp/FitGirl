# chad.dll (see src/chad.cpp).   runtime/chad/chad.dll   target chad_dll
set(_c "${CMAKE_CURRENT_SOURCE_DIR}")
harness_runtime_dll(chad chad SOURCES "${_c}/src/chad.cpp" DEF "${_c}/chad.def")
add_custom_target(chad_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/chad/chad.dll")
add_dependencies(chad_dll runtime_import_libs)
