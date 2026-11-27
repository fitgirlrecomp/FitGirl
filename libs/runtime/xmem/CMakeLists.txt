# xmem.dll (see src/xmem.cpp) and the pure headers the native unit tests use.
#   runtime/xmem/xmem.dll         target xmem_dll
#   runtime/xmem-fault/xmem.dll   target xmem_dll_fault: XMEM_FAULT_NO_PLACEHOLDER, a negative
#                                 control for the tests only
add_library(xmem_headers INTERFACE)
target_include_directories(xmem_headers INTERFACE include)

set(_x "${CMAKE_CURRENT_SOURCE_DIR}")
set(_x_args SOURCES "${_x}/src/xmem.cpp" DEF "${_x}/xmem.def" INCLUDES "${_x}/include"
    DEPENDS "${_x}/include/xmem/translate.hpp" "${_x}/include/xmem/page_table.hpp")
harness_runtime_dll(xmem xmem ${_x_args})
harness_runtime_dll(xmem xmem-fault ${_x_args} DEFINES -DXMEM_FAULT_NO_PLACEHOLDER)
add_custom_target(xmem_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/xmem/xmem.dll")
add_custom_target(xmem_dll_fault ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/xmem-fault/xmem.dll")
add_dependencies(xmem_dll runtime_import_libs)
add_dependencies(xmem_dll_fault runtime_import_libs)
