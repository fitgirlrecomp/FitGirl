# GameInput.dll (see src/gameinput.cpp).   runtime/gameinput/GameInput.dll
harness_runtime_dll(GameInput gameinput
                    SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/gameinput.cpp" "${HARNESS_RUNTIME_COMMON}/src/com.cpp"
                    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/pad_input.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/com.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/guid.hpp"
                    DEF "${CMAKE_CURRENT_SOURCE_DIR}/gameinput.def")
add_custom_target(gameinput_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/gameinput/GameInput.dll")
add_dependencies(gameinput_dll runtime_import_libs)
