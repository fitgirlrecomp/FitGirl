# xshader C ABI guard (ADR-0001 section 3.5): the golden snapshot xsh_abi.golden of
# libs/shader/include/shader/shader_c.h, and three negative controls showing the check fails on a
# layout change without a bump, on a bump without a snapshot update, and on a declaration the
# snapshot does not list. CPU only; labelled contract (`ctest -L contract`).
add_executable(xsh_abi_snapshot xsh_abi_snapshot.cpp)
target_include_directories(xsh_abi_snapshot PRIVATE "${CMAKE_SOURCE_DIR}/libs/shader/include")
target_compile_definitions(xsh_abi_snapshot PRIVATE
    XSH_ABI_HEADER="${CMAKE_SOURCE_DIR}/libs/shader/include/shader/shader_c.h")

set(_golden "${CMAKE_CURRENT_SOURCE_DIR}/xsh_abi.golden")
add_test(NAME xsh_abi_snapshot COMMAND xsh_abi_snapshot --check "${_golden}")
foreach(_control layout version uncovered)
    add_test(NAME xsh_abi_snapshot_control_${_control}
             COMMAND "${CMAKE_COMMAND}" -DTOOL=$<TARGET_FILE:xsh_abi_snapshot> -DGOLDEN=${_golden}
                     -DHEADER=${CMAKE_SOURCE_DIR}/libs/shader/include/shader/shader_c.h
                     -DCONTROL=${_control} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/control-${_control}
                     -P "${CMAKE_CURRENT_SOURCE_DIR}/control.cmake")
    list(APPEND _tests xsh_abi_snapshot_control_${_control})
endforeach()
set_tests_properties(xsh_abi_snapshot ${_tests} PROPERTIES LABELS "cpu;contract" TIMEOUT 60)
