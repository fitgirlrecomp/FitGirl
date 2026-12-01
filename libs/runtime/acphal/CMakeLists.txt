# AcpHal.dll (see src/acphal.cpp) and the pure header the native unit tests use.
#   runtime/acphal/AcpHal.dll   target acphal_dll
add_library(acphal_headers INTERFACE)
target_include_directories(acphal_headers INTERFACE include)

set(_a "${CMAKE_CURRENT_SOURCE_DIR}")
harness_runtime_dll(AcpHal acphal SOURCES "${_a}/src/acphal.cpp" "${HARNESS_RUNTIME_COMMON}/src/com.cpp" DEF "${_a}/acphal.def"
                    INCLUDES "${_a}/include" DEPENDS "${_a}/include/acphal/apu_heap.hpp" "${HARNESS_RUNTIME_COMMON}/include/rt/com.hpp")
add_custom_target(acphal_dll ALL DEPENDS "${CMAKE_BINARY_DIR}/runtime/acphal/AcpHal.dll")
add_dependencies(acphal_dll runtime_import_libs)
