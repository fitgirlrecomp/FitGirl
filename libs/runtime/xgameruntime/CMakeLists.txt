# xgameruntime.dll (see src/xgameruntime.cpp).   runtime/xgameruntime/xgameruntime.dll
harness_runtime_dll(xgameruntime xgameruntime SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/xgameruntime.cpp"
                            "${HARNESS_RUNTIME_COMMON}/src/com.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/providers.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/xasync.cpp"
                            "${CMAKE_CURRENT_SOURCE_DIR}/src/gamesave.cpp"
                    DEPENDS "${HARNESS_RUNTIME_COMMON}/include/rt/com.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/guid.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/providers.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/src/xasync.hpp"
                    DEF "${CMAKE_CURRENT_SOURCE_DIR}/xgameruntime.def")
add_custom_target(xgameruntime_dll ALL
                  DEPENDS "${CMAKE_BINARY_DIR}/runtime/xgameruntime/xgameruntime.dll")
add_dependencies(xgameruntime_dll runtime_import_libs)
