# XCRDAPI.dll, the console's DirectStorage (see src/xcrdapi.cpp).   runtime/xcrdapi/XCRDAPI.dll
harness_runtime_dll(XCRDAPI xcrdapi
                    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/xcrdapi.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/queue.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/request.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/block_codec.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/title_diag.cpp" "${HARNESS_RUNTIME_COMMON}/src/com.cpp"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/storage.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/com.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/guid.hpp"
                    DEF "${CMAKE_CURRENT_SOURCE_DIR}/xcrdapi.def")
add_custom_target(xcrdapi_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/xcrdapi/XCRDAPI.dll")
add_dependencies(xcrdapi_dll runtime_import_libs)
