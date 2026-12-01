# Runtime test programs (own sources in tests/fixtures/runtime), built as PE32+ and run
# under Wine by tests/runtime/run_wine.sh. Included from tests/CMakeLists.txt after
# PeFixtures.cmake (reuses HARNESS_PE_CLANG).

find_program(HARNESS_LLVM_DLLTOOL NAMES llvm-dlltool-19 llvm-dlltool HINTS /usr/lib/llvm-19/bin
             REQUIRED)

set(_rt_src "${CMAKE_SOURCE_DIR}/tests/fixtures/runtime")
set(_rt_out "${CMAKE_BINARY_DIR}/fixtures/runtime")
set(_rt_cc "${HARNESS_PE_CLANG}" --target=x86_64-pc-windows-msvc -fuse-ld=lld -nostdlib
           -ffreestanding -fno-stack-protector -mno-stack-arg-probe -O1 -Wl,/Brepro)

add_custom_command(
    OUTPUT "${_rt_out}/kernel32.lib"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_rt_out}"
    COMMAND "${HARNESS_LLVM_DLLTOOL}" -m i386:x86-64 -d "${_rt_src}/tls/kernel32.def"
            -l "${_rt_out}/kernel32.lib"
    DEPENDS "${_rt_src}/tls/kernel32.def"
    COMMENT "Import library kernel32.lib (from tls/kernel32.def)"
    VERBATIM)

# harness_tls_variant(<variant> <extra cflags...>): tlsfix.dll + tls_test.exe in one directory.
function(harness_tls_variant variant)
    set(out "${_rt_out}/tls-${variant}")
    add_custom_command(
        OUTPUT "${out}/tlsfix.dll" "${out}/tlsfix.lib"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${out}"
        COMMAND ${_rt_cc} ${ARGN} -shared -o "${out}/tlsfix.dll" "${_rt_src}/tls/tlsfix.c"
                -Wl,/entry:_DllMainCRTStartup "-Wl,/implib:${out}/tlsfix.lib"
        DEPENDS "${_rt_src}/tls/tlsfix.c"
        COMMENT "Runtime fixture tls-${variant}/tlsfix.dll"
        VERBATIM)
    add_custom_command(
        OUTPUT "${out}/tls_test.exe"
        COMMAND ${_rt_cc} -o "${out}/tls_test.exe" "${_rt_src}/tls/tls_test.c"
                "${out}/tlsfix.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start
                -Wl,/subsystem:console
        DEPENDS "${_rt_src}/tls/tls_test.c" "${out}/tlsfix.lib" "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture tls-${variant}/tls_test.exe"
        VERBATIM)
    set(HARNESS_TLS_OUTPUTS ${HARNESS_TLS_OUTPUTS} "${out}/tls_test.exe" "${out}/tlsfix.dll"
        PARENT_SCOPE)
endfunction()

set(HARNESS_TLS_OUTPUTS)
harness_tls_variant(implicit)                       # __declspec(thread) variable
harness_tls_variant(control-shared -DTLS_CONTROL_SHARED) # negative control: plain global
add_custom_target(runtime_fixtures ALL DEPENDS ${HARNESS_TLS_OUTPUTS})

# Same private prefix as pe_runtime_layout (tests/CMakeLists.txt).
set(_wine_prefix "${CMAKE_BINARY_DIR}/pe-test-prefix")
add_test(NAME wine_tls_per_thread
         COMMAND "${CMAKE_SOURCE_DIR}/tests/runtime/run_wine.sh" "${_wine_prefix}" 0
                 "${_rt_src}/tls/expected-pass.txt" "${_rt_out}/tls-implicit/tls_test.exe")
# The control must FAIL (exit 1): a shared global cannot give each thread its own value.
add_test(NAME wine_tls_control_shared_fails
         COMMAND "${CMAKE_SOURCE_DIR}/tests/runtime/run_wine.sh" "${_wine_prefix}" 1 -
                 "${_rt_out}/tls-control-shared/tls_test.exe")
set_tests_properties(wine_tls_per_thread wine_tls_control_shared_fails PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_tls_per_thread wine_tls_control_shared_fails PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# --- Diagnostic stub DLLs (cmake/StubDll.cmake) --------------------------------------------
include(${CMAKE_SOURCE_DIR}/cmake/StubDll.cmake)
set(_stub_out "${_rt_out}/stub")
harness_stub_dll(DLL stubfix.dll SPEC "${_rt_src}/stub/stubfix.spec" OUTPUT_DIR "${_stub_out}"
                 KERNEL32_LIB "${_rt_out}/kernel32.lib" DLL_VAR _stub_dll IMPLIB_VAR _stub_lib)
set(_stub_outputs "${_stub_dll}")
foreach(probe load name ordinal assumed args)
    add_custom_command(
        OUTPUT "${_stub_out}/probe_${probe}.exe"
        COMMAND ${_rt_cc} -o "${_stub_out}/probe_${probe}.exe" "${_rt_src}/stub/probe_${probe}.c"
                "${_stub_lib}" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_rt_src}/stub/probe_${probe}.c" "${_rt_src}/stub/probe_common.h" "${_stub_lib}"
                "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture stub/probe_${probe}.exe"
        VERBATIM)
    list(APPEND _stub_outputs "${_stub_out}/probe_${probe}.exe")
endforeach()
add_custom_target(stub_fixtures ALL DEPENDS ${_stub_outputs})

set(_run_wine "${CMAKE_SOURCE_DIR}/tests/runtime/run_wine.sh")
set(_loaded "${_rt_src}/stub/expected-loaded.txt")
# Control: importing a stub without calling it loads and exits 0, with no stub message.
add_test(NAME wine_stub_import_only
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_loaded}" "${_stub_out}/probe_load.exe")
add_test(NAME wine_stub_call_by_name
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE} "${_loaded}"
                 "${_stub_out}/probe_name.exe" "harness-stub: stubfix.dll!alpha called")
add_test(NAME wine_stub_call_by_ordinal
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE} "${_loaded}"
                 "${_stub_out}/probe_ordinal.exe" "harness-stub: stubfix.dll!#7 called")
# Exploratory stub: returns its configured value and logs the assumption on every call.
add_test(NAME wine_stub_assumed_return
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE}
                 "${_rt_src}/stub/expected-assumed.txt" "${_stub_out}/probe_assumed.exe"
                 "harness-stub: stubfix.dll!gamma returning 0x000000000000002a (ASSUMED")
# Control for the register log: known arguments must appear as rcx, rdx, r8, r9.
add_test(NAME wine_stub_logs_arguments
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE} "${_loaded}"
                 "${_stub_out}/probe_args.exe"
                 "rcx=0x0000000000001111 rdx=0x2222000000000000 r8=0x0000000000003000 r9=0x0000000000000004")
set(_stub_tests wine_stub_import_only wine_stub_call_by_name wine_stub_call_by_ordinal
    wine_stub_assumed_return wine_stub_logs_arguments)
set_tests_properties(${_stub_tests} PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix
                     TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(${_stub_tests} PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# --- TLS callbacks and TLS in a DLL loaded with LoadLibraryW ---------------------------------
set(_tls_extra_tests)
foreach(variant cb cb-control-none)
    set(out "${_rt_out}/tls-${variant}")
    set(flags)
    if(variant STREQUAL "cb-control-none")
        set(flags -DTLS_NO_CALLBACKS)
    endif()
    add_custom_command(
        OUTPUT "${out}/tlscb.dll" "${out}/tlscb.lib"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${out}"
        COMMAND ${_rt_cc} ${flags} -shared -o "${out}/tlscb.dll" "${_rt_src}/tls/tlscb.c"
                -Wl,/entry:_DllMainCRTStartup "-Wl,/implib:${out}/tlscb.lib"
        DEPENDS "${_rt_src}/tls/tlscb.c"
        COMMENT "Runtime fixture tls-${variant}/tlscb.dll"
        VERBATIM)
    add_custom_command(
        OUTPUT "${out}/tls_cb_test.exe"
        COMMAND ${_rt_cc} -o "${out}/tls_cb_test.exe" "${_rt_src}/tls/tls_cb_test.c"
                "${out}/tlscb.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start
                -Wl,/subsystem:console
        DEPENDS "${_rt_src}/tls/tls_cb_test.c" "${_rt_src}/tls/common.h" "${out}/tlscb.lib"
                "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture tls-${variant}/tls_cb_test.exe"
        VERBATIM)
    list(APPEND HARNESS_TLS_EXTRA "${out}/tls_cb_test.exe" "${out}/tlscb.dll")
endforeach()
foreach(variant implicit control-shared)
    set(out "${_rt_out}/tls-${variant}")
    add_custom_command(
        OUTPUT "${out}/tls_dyn_test.exe"
        COMMAND ${_rt_cc} -o "${out}/tls_dyn_test.exe" "${_rt_src}/tls/tls_dyn_test.c"
                "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_rt_src}/tls/tls_dyn_test.c" "${_rt_src}/tls/common.h"
                "${_rt_out}/kernel32.lib" "${out}/tlsfix.dll"
        COMMENT "Runtime fixture tls-${variant}/tls_dyn_test.exe"
        VERBATIM)
    list(APPEND HARNESS_TLS_EXTRA "${out}/tls_dyn_test.exe")
endforeach()
add_custom_target(runtime_tls_extra_fixtures ALL DEPENDS ${HARNESS_TLS_EXTRA})

add_test(NAME wine_tls_callbacks
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/tls/expected-cb-pass.txt"
                 "${_rt_out}/tls-cb/tls_cb_test.exe")
# Control: without callbacks the attach/detach counts stay 0, so the test must FAIL.
add_test(NAME wine_tls_callbacks_control_none_fails
         COMMAND "${_run_wine}" "${_wine_prefix}" 1 -
                 "${_rt_out}/tls-cb-control-none/tls_cb_test.exe")
add_test(NAME wine_tls_loadlibrary
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/tls/expected-dyn-pass.txt"
                 "${_rt_out}/tls-implicit/tls_dyn_test.exe")
# Control: the shared-global DLL loaded dynamically must FAIL the same checks.
add_test(NAME wine_tls_loadlibrary_control_shared_fails
         COMMAND "${_run_wine}" "${_wine_prefix}" 1 -
                 "${_rt_out}/tls-control-shared/tls_dyn_test.exe")
set(_tls_extra_tests wine_tls_callbacks wine_tls_callbacks_control_none_fails
    wine_tls_loadlibrary wine_tls_loadlibrary_control_shared_fails)
set_tests_properties(${_tls_extra_tests} PROPERTIES SKIP_RETURN_CODE 77
                     RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(${_tls_extra_tests} PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# --- Placeholder contract of the host and our xmem.dll (libs/runtime/xmem) -----------------
# placeholder_test: VirtualAlloc2 / MapViewOfFile3 / UnmapViewOfFile2 behaviour that xmem.dll
# relies on; the control reserves without MEM_RESERVE_PLACEHOLDER and must fail.
# xmem_test: our xmem.dll; the control runs it against the fault-injected DLL and must fail.
# xmem_stub: an unimplemented export must log and exit with the stub code.
set(_xm_src "${_rt_src}/xmem")
set(_xm_out "${_rt_out}/xmem")
set(_xm_ctl "${_rt_out}/xmem-control")
set(_xm_dll "${CMAKE_BINARY_DIR}/runtime/xmem")
set(_xm_fault "${CMAKE_BINARY_DIR}/runtime/xmem-fault")
set(_xm_outputs)
foreach(variant test control)
    set(flags)
    if(variant STREQUAL "control")
        set(flags -DXMEM_CONTROL_NO_PLACEHOLDER)
    endif()
    add_custom_command(
        OUTPUT "${_xm_out}/placeholder_${variant}.exe"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xm_out}"
        COMMAND ${_rt_cc} ${flags} -o "${_xm_out}/placeholder_${variant}.exe"
                "${_xm_src}/placeholder_test.c" "${_rt_out}/kernel32.lib" -Wl,/entry:start
                -Wl,/subsystem:console
        DEPENDS "${_xm_src}/placeholder_test.c" "${_rt_src}/tls/common.h"
                "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture xmem/placeholder_${variant}.exe"
        VERBATIM)
    list(APPEND _xm_outputs "${_xm_out}/placeholder_${variant}.exe")
endforeach()
# dir, exe name, DLL directory, extra cflags
function(harness_xmem_program dir exe dll_dir)
    add_custom_command(
        OUTPUT "${dir}/${exe}" "${dir}/xmem.dll"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${dll_dir}/xmem.dll" "${dir}/xmem.dll"
        COMMAND ${_rt_cc} ${ARGN} -o "${dir}/${exe}" "${_xm_src}/xmem_test.c"
                "${dll_dir}/xmem.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start
                -Wl,/subsystem:console
        DEPENDS "${_xm_src}/xmem_test.c" "${_rt_src}/tls/common.h" "${dll_dir}/xmem.dll"
                "${dll_dir}/xmem.lib" "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture ${exe} against ${dll_dir}/xmem.dll"
        VERBATIM)
endfunction()
harness_xmem_program("${_xm_out}" xmem_test.exe "${_xm_dll}")
harness_xmem_program("${_xm_ctl}" xmem_test.exe "${_xm_fault}")
harness_xmem_program("${_rt_out}/xmem-stub" xmem_stub.exe "${_xm_dll}" -DXMEM_CALL_STUB)
list(APPEND _xm_outputs "${_xm_out}/xmem_test.exe" "${_xm_ctl}/xmem_test.exe"
     "${_rt_out}/xmem-stub/xmem_stub.exe")
# xmem_model: random scatter / single maps against a model (strict: every slot exact; loose:
# only the slots the test mapped, since read-ahead may show pages early by design).
set(_xm_model "${_rt_out}/xmem-model")
foreach(variant strict loose)
    set(flags)
    if(variant STREQUAL "loose")
        set(flags -DLOOSE)
    endif()
    add_custom_command(
        OUTPUT "${_xm_model}/xmem_model_${variant}.exe"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xm_model}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_xm_dll}/xmem.dll" "${_xm_model}/xmem.dll"
        COMMAND ${_rt_cc} ${flags} -o "${_xm_model}/xmem_model_${variant}.exe" "${_xm_src}/xmem_model.c"
                "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_xm_src}/xmem_model.c" "${_rt_src}/tls/common.h" "${_xm_dll}/xmem.dll"
                "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture xmem-model/xmem_model_${variant}.exe"
        VERBATIM)
    list(APPEND _xm_outputs "${_xm_model}/xmem_model_${variant}.exe")
endforeach()
add_custom_command(
    OUTPUT "${_xm_model}/xmem_window.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xm_model}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_xm_dll}/xmem.dll" "${_xm_model}/xmem.dll"
    COMMAND ${_rt_cc} -o "${_xm_model}/xmem_window.exe" "${_xm_src}/xmem_window.c"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_xm_src}/xmem_window.c" "${_rt_src}/tls/common.h" "${_xm_dll}/xmem.dll"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture xmem-model/xmem_window.exe"
    VERBATIM)
list(APPEND _xm_outputs "${_xm_model}/xmem_window.exe")
add_custom_command(
    OUTPUT "${_xm_model}/xmem_window_late.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xm_model}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_xm_dll}/xmem.dll" "${_xm_model}/xmem.dll"
    COMMAND ${_rt_cc} -o "${_xm_model}/xmem_window_late.exe" "${_xm_src}/xmem_window_late.c"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_xm_src}/xmem_window_late.c" "${_rt_src}/tls/common.h" "${_xm_dll}/xmem.dll"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture xmem-model/xmem_window_late.exe"
    VERBATIM)
list(APPEND _xm_outputs "${_xm_model}/xmem_window_late.exe")
add_custom_command(
    OUTPUT "${_xm_model}/xmem_hidden.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xm_model}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_xm_dll}/xmem.dll" "${_xm_model}/xmem.dll"
    COMMAND ${_rt_cc} -o "${_xm_model}/xmem_hidden.exe" "${_xm_src}/xmem_hidden.c"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_xm_src}/xmem_hidden.c" "${_rt_src}/tls/common.h" "${_xm_dll}/xmem.dll"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture xmem-model/xmem_hidden.exe"
    VERBATIM)
list(APPEND _xm_outputs "${_xm_model}/xmem_hidden.exe")
add_custom_target(xmem_fixtures ALL DEPENDS ${_xm_outputs})
add_dependencies(xmem_fixtures xmem_dll xmem_dll_fault)

add_test(NAME wine_placeholder_contract
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_xm_src}/expected-placeholder-pass.txt"
                 "${_xm_out}/placeholder_test.exe")
add_test(NAME wine_placeholder_control_plain_fails
         COMMAND "${_run_wine}" "${_wine_prefix}" 1 - "${_xm_out}/placeholder_control.exe")
add_test(NAME wine_xmem_dll
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_xm_src}/expected-xmem-pass.txt"
                 "${_xm_out}/xmem_test.exe" "debug-output: xmem-test debug string 42")
add_test(NAME wine_xmem_model_strict
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_xm_src}/expected-xmem-model.txt"
                 "${_xm_model}/xmem_model_strict.exe")
add_test(NAME wine_xmem_model_loose
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_xm_src}/expected-xmem-model.txt"
                 "${_xm_model}/xmem_model_loose.exe")
# Negative control: with read-ahead on, the strict model must see the early pages.
add_test(NAME wine_xmem_model_strict_sees_read_ahead
         COMMAND "${_run_wine}" "${_wine_prefix}" 1 - "${_xm_model}/xmem_model_strict.exe")
add_test(NAME wine_xmem_remap_window
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_xm_src}/expected-xmem-window.txt"
                 "${_xm_model}/xmem_window.exe")
# Negative control: without the window handler the reader faults during the remaps (5: the exit
# status of a process ended by an unhandled access violation under this Wine).
add_test(NAME wine_xmem_remap_window_control_faults
         COMMAND "${_run_wine}" "${_wine_prefix}" 5 - "${_xm_model}/xmem_window.exe")
# Late handler (boot n1): another handler ahead of xmem's delays every fault while later windows
# follow the split's; the readers must still never fault. Control: without the window handler.
add_test(NAME wine_xmem_remap_window_late
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_xm_src}/expected-xmem-window-late.txt"
                 "${_xm_model}/xmem_window_late.exe")
add_test(NAME wine_xmem_remap_window_late_control_faults
         COMMAND "${_run_wine}" "${_wine_prefix}" 5 - "${_xm_model}/xmem_window_late.exe")
# Hidden pages (boot n1): unmapping a page inside a view and mapping the same page again never
# maps its neighbours again. Control: XMEM_HIDE=0 (always split) makes the readers fault.
add_test(NAME wine_xmem_hidden_pages
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_xm_src}/expected-xmem-hidden.txt"
                 "${_xm_model}/xmem_hidden.exe")
add_test(NAME wine_xmem_hidden_pages_control_split
         COMMAND "${_run_wine}" "${_wine_prefix}" 1 - "${_xm_model}/xmem_hidden.exe")
set(_xm_model_tests wine_xmem_hidden_pages wine_xmem_hidden_pages_control_split wine_xmem_model_strict wine_xmem_model_loose wine_xmem_model_strict_sees_read_ahead
    wine_xmem_remap_window wine_xmem_remap_window_control_faults wine_xmem_remap_window_late
    wine_xmem_remap_window_late_control_faults)
set_tests_properties(${_xm_model_tests} PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 900)
set(_xm_model_env)
if(HARNESS_PE_WINE)
    list(APPEND _xm_model_env "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()
if(_xm_model_env)
    set_tests_properties(wine_xmem_model_loose wine_xmem_model_strict_sees_read_ahead
                         wine_xmem_remap_window wine_xmem_remap_window_late wine_xmem_hidden_pages
                         PROPERTIES ENVIRONMENT "${_xm_model_env}")
endif()
set_tests_properties(wine_xmem_hidden_pages_control_split PROPERTIES ENVIRONMENT "${_xm_model_env};XMEM_HIDE=0")
set_tests_properties(wine_xmem_remap_window_control_faults wine_xmem_remap_window_late_control_faults PROPERTIES
                     ENVIRONMENT "${_xm_model_env};XMEM_REMAP_WINDOW=0")
set_tests_properties(wine_xmem_model_strict PROPERTIES ENVIRONMENT "${_xm_model_env};XMEM_PREFETCH=0")
add_test(NAME wine_xmem_dll_control_fault_fails
         COMMAND "${_run_wine}" "${_wine_prefix}" 1 - "${_xm_ctl}/xmem_test.exe")
add_test(NAME wine_xmem_dll_stub_exits
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE}
                 "${_xm_src}/expected-xmem-stub.txt" "${_rt_out}/xmem-stub/xmem_stub.exe"
                 "harness-stub: xmem.dll!XMemVirtualQuery called (unimplemented), return address 0x")
set(_xm_tests wine_placeholder_contract wine_placeholder_control_plain_fails wine_xmem_dll
    wine_xmem_dll_control_fault_fails wine_xmem_dll_stub_exits)
set_tests_properties(${_xm_tests} PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix
                     TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(${_xm_tests} PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# --- Our xgameruntime.dll (libs/runtime/xgameruntime) ---------------------------------------
set(_xg_out "${_rt_out}/xgameruntime")
set(_xg_dll "${CMAKE_BINARY_DIR}/runtime/xgameruntime/xgameruntime.dll")
add_custom_command(
    OUTPUT "${_xg_out}/xgr_test.exe" "${_xg_out}/xgameruntime.dll"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xg_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_xg_dll}" "${_xg_out}/xgameruntime.dll"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_rt_src}/xgameruntime/MicrosoftGame.Config" "${_xg_out}/MicrosoftGame.Config"
    COMMAND ${_rt_cc} -o "${_xg_out}/xgr_test.exe" "${_rt_src}/xgameruntime/xgr_test.c"
            "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_rt_src}/xgameruntime/xgr_test.c" "${_rt_src}/tls/common.h" "${_xg_dll}"
            "${_rt_out}/kernel32.lib" "${_rt_src}/xgameruntime/MicrosoftGame.Config"
    COMMENT "Runtime fixture xgameruntime/xgr_test.exe"
    VERBATIM)
add_custom_command(
    OUTPUT "${_xg_out}/xgr_slot.exe"
    COMMAND ${_rt_cc} -DXGR_CALL_SLOT -o "${_xg_out}/xgr_slot.exe"
            "${_rt_src}/xgameruntime/xgr_test.c" "${_rt_out}/kernel32.lib" -Wl,/entry:start
            -Wl,/subsystem:console
    DEPENDS "${_rt_src}/xgameruntime/xgr_test.c" "${_rt_src}/tls/common.h" "${_xg_out}/xgameruntime.dll"
            "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture xgameruntime/xgr_slot.exe"
    VERBATIM)
add_custom_target(xgameruntime_fixtures ALL DEPENDS "${_xg_out}/xgr_test.exe" "${_xg_out}/xgr_slot.exe")
add_dependencies(xgameruntime_fixtures xgameruntime_dll)
add_test(NAME wine_xgameruntime_refuse
         COMMAND "${_run_wine}" "${_wine_prefix}" 0
                 "${_rt_src}/xgameruntime/expected-xgr-refuse.txt" "${_xg_out}/xgr_test.exe"
                 "provider={44332211-6655-8877-99aa-bbccddeeff00} iid={00000001-0002-0003-0405-060708090a0b}")
add_test(NAME wine_xgameruntime_stop
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE}
                 "${_rt_src}/xgameruntime/expected-xgr-stop.txt" "${_xg_out}/xgr_test.exe"
                 "harness-stub: xgameruntime.dll!QueryApiImpl called (unimplemented)")
# An unimplemented method of a served object must log its object and slot and exit with 86.
add_test(NAME wine_xgameruntime_slot_stub
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE}
                 "${_rt_src}/xgameruntime/expected-xgr-slot.txt" "${_xg_out}/xgr_slot.exe"
                 "harness-stub: xgameruntime.dll!task-queue[slot 20 offset 0x00000000000000a0] called (unimplemented)")
set(_xg_env_refuse "XGR_QUERY=refuse" "XGR_PERSISTENT_LOCAL_STORAGE=S:\\fixture" "XGR_GAMESAVE_ROOT=C:\\windows\\temp")
set(_xg_env_stop "XGR_PERSISTENT_LOCAL_STORAGE=S:\\fixture" "XGR_GAMESAVE_ROOT=C:\\windows\\temp")
if(HARNESS_PE_WINE)
    list(APPEND _xg_env_refuse "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    list(APPEND _xg_env_stop "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()
set_tests_properties(wine_xgameruntime_refuse wine_xgameruntime_stop wine_xgameruntime_slot_stub PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
set_tests_properties(wine_xgameruntime_refuse PROPERTIES ENVIRONMENT "${_xg_env_refuse}")
set_tests_properties(wine_xgameruntime_stop wine_xgameruntime_slot_stub PROPERTIES
                     ENVIRONMENT "${_xg_env_stop}")

# --- Our AcpHal.dll (libs/runtime/acphal) ---------------------------------------------------
# The title's sequence (heap, SHAPE contexts, IAcpHal Connect / SubmitCommand) with positive and
# negative controls; a command type not examined yet must stop with exit 86.
set(_ah_out "${_rt_out}/acphal")
set(_ah_dll "${CMAKE_BINARY_DIR}/runtime/acphal/AcpHal.dll")
foreach(_ah_variant test unexamined)
    set(_ah_flags)
    if(_ah_variant STREQUAL "unexamined")
        set(_ah_flags -DACPHAL_UNEXAMINED_COMMAND)
    endif()
    add_custom_command(
        OUTPUT "${_ah_out}/acphal_${_ah_variant}.exe"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ah_out}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_ah_dll}" "${_ah_out}/AcpHal.dll"
        COMMAND ${_rt_cc} ${_ah_flags} -o "${_ah_out}/acphal_${_ah_variant}.exe" "${_rt_src}/acphal/acphal_test.c"
                "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_rt_src}/acphal/acphal_test.c" "${_rt_src}/tls/common.h" "${_ah_dll}" "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture acphal/acphal_${_ah_variant}.exe"
        VERBATIM)
endforeach()
add_custom_target(acphal_fixtures ALL DEPENDS "${_ah_out}/acphal_test.exe" "${_ah_out}/acphal_unexamined.exe")
add_dependencies(acphal_fixtures acphal_dll)
add_test(NAME wine_acphal
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/acphal/expected-acphal.txt" "${_ah_out}/acphal_test.exe")
add_test(NAME wine_acphal_unexamined_command_stops
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE} - "${_ah_out}/acphal_unexamined.exe"
                 "harness-stub: AcpHal.dll!IAcpHal::SubmitCommand (command type not examined)")
set_tests_properties(wine_acphal wine_acphal_unexamined_command_stops PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_acphal wine_acphal_unexamined_command_stops PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# --- Our xapu.dll and chad.dll (libs/runtime/xapu, libs/runtime/chad) -----------------------
# The title's connection arguments; control: a write past XApu's shared region must fault.
set(_au_out "${_rt_out}/audio")
foreach(_au_variant test past)
    set(_au_flags)
    if(_au_variant STREQUAL "past")
        set(_au_flags -DAUDIO_PAST_REGION)
    endif()
    add_custom_command(
        OUTPUT "${_au_out}/audio_${_au_variant}.exe"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_au_out}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_BINARY_DIR}/runtime/xapu/xapu.dll" "${_au_out}/xapu.dll"
        COMMAND "${CMAKE_COMMAND}" -E copy "${CMAKE_BINARY_DIR}/runtime/chad/chad.dll" "${_au_out}/chad.dll"
        COMMAND ${_rt_cc} ${_au_flags} -o "${_au_out}/audio_${_au_variant}.exe" "${_rt_src}/audio/audio_test.c"
                "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_rt_src}/audio/audio_test.c" "${_rt_src}/tls/common.h" "${_rt_out}/kernel32.lib"
                "${CMAKE_BINARY_DIR}/runtime/xapu/xapu.dll" "${CMAKE_BINARY_DIR}/runtime/chad/chad.dll"
        COMMENT "Runtime fixture audio/audio_${_au_variant}.exe"
        VERBATIM)
endforeach()
add_custom_target(audio_fixtures ALL DEPENDS "${_au_out}/audio_test.exe" "${_au_out}/audio_past.exe")
add_dependencies(audio_fixtures xapu_dll chad_dll)
add_test(NAME wine_audio_xapu_chad
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/audio/expected-audio.txt" "${_au_out}/audio_test.exe")
add_test(NAME wine_audio_past_region_faults
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 - "${_au_out}/audio_past.exe")
set_tests_properties(wine_audio_past_region_faults PROPERTIES WILL_FAIL TRUE)
set_tests_properties(wine_audio_xapu_chad wine_audio_past_region_faults PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_audio_xapu_chad wine_audio_past_region_faults PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# --- Our GameInput.dll (libs/runtime/gameinput) ---------------------------------------------
# The test imports GameInputCreate by ordinal 1 through its own import library, as the title
# does, so Wine's loader picks between our DLL beside the program and its builtin.
set(_gi_src "${_rt_src}/gameinput")
set(_gi_out "${_rt_out}/gameinput")
set(_gi_dll "${CMAKE_BINARY_DIR}/runtime/gameinput/GameInput.dll")
add_custom_command(
    OUTPUT "${_gi_out}/GameInput-import.lib"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gi_out}"
    COMMAND "${HARNESS_LLVM_DLLTOOL}" -m i386:x86-64 -d "${_gi_src}/gameinput.def"
            -l "${_gi_out}/GameInput-import.lib"
    DEPENDS "${_gi_src}/gameinput.def"
    COMMENT "Import library GameInput (ordinal 1) for the GameInput test"
    VERBATIM)
set(_gi_outputs)
foreach(variant test slot nopad)
    set(flags)
    if(variant STREQUAL "slot")
        set(flags -DGI_CALL_SLOT)
    elseif(variant STREQUAL "nopad")
        set(flags -DGI_NO_PAD)
    endif()
    add_custom_command(
        OUTPUT "${_gi_out}/gi_${variant}.exe"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_gi_dll}" "${_gi_out}/GameInput.dll"
        COMMAND ${_rt_cc} ${flags} -o "${_gi_out}/gi_${variant}.exe" "${_gi_src}/gi_test.c"
                "${_gi_out}/GameInput-import.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start
                -Wl,/subsystem:console
        DEPENDS "${_gi_src}/gi_test.c" "${_rt_src}/tls/common.h" "${_gi_dll}"
                "${_gi_out}/GameInput-import.lib" "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture gameinput/gi_${variant}.exe"
        VERBATIM)
    list(APPEND _gi_outputs "${_gi_out}/gi_${variant}.exe")
endforeach()
add_custom_target(gameinput_fixtures ALL DEPENDS ${_gi_outputs})
add_dependencies(gameinput_fixtures gameinput_dll)
add_test(NAME wine_gameinput_dll
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_gi_src}/expected-gi-pass.txt"
                 "${_gi_out}/gi_test.exe")
add_test(NAME wine_gameinput_slot_stub
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE}
                 "${_gi_src}/expected-gi-slot.txt" "${_gi_out}/gi_slot.exe"
                 "harness-stub: GameInput.dll!IGameInput[slot 7 offset 0x0000000000000038] called (unimplemented)")
# Negative control: GAMEINPUT_PAD=0 leaves no device (the layer before the virtual pad).
add_test(NAME wine_gameinput_nopad
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_gi_src}/expected-gi-nopad.txt"
                 "${_gi_out}/gi_nopad.exe")
set_tests_properties(wine_gameinput_dll wine_gameinput_slot_stub wine_gameinput_nopad PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
set(_gi_env)
if(HARNESS_PE_WINE)
    list(APPEND _gi_env "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()
if(_gi_env)
    set_tests_properties(wine_gameinput_dll wine_gameinput_slot_stub PROPERTIES
                         ENVIRONMENT "${_gi_env}")
endif()
set_tests_properties(wine_gameinput_nopad PROPERTIES ENVIRONMENT "${_gi_env};GAMEINPUT_PAD=0")

# --- Our XCRDAPI.dll (libs/runtime/xcrdapi) -------------------------------------------------
set(_ds_src "${_rt_src}/xcrdapi")
set(_ds_out "${_rt_out}/xcrdapi")
set(_ds_dll "${CMAKE_BINARY_DIR}/runtime/xcrdapi/XCRDAPI.dll")
set(_ds_outputs)
set(HARNESS_DS_TEST_ZLIB "" CACHE FILEPATH "Optional Windows x64 zlib1.dll for the DirectStorage codec fixture")
# zlib-builtin: the zlib checks of queue_test.c with no zlib1.dll (the built-in decoder).
set(_ds_variants test unknown queue zlib-builtin)
if(HARNESS_DS_TEST_ZLIB)
    list(APPEND _ds_variants zlib)
endif()
set(_ds_tests wine_xcrdapi_factory wine_xcrdapi_unknown_iid_stops)
foreach(variant IN LISTS _ds_variants)
    set(out "${_ds_out}/${variant}")
    set(src "${_ds_src}/ds_test.c")
    set(codec_copy)
    set(codec_dep)
    set(codec_output)
    set(flags)
    if(variant STREQUAL "unknown")
        set(flags -DDS_UNKNOWN)
    elseif(variant STREQUAL "queue" OR variant MATCHES "^zlib")
        set(src "${_ds_src}/queue_test.c")
        if(variant STREQUAL "zlib-builtin")
            set(flags -DWITH_ZLIB)
        elseif(variant STREQUAL "zlib")
            set(flags -DWITH_ZLIB)
            set(codec_dep "${HARNESS_DS_TEST_ZLIB}")
            set(codec_output "${out}/zlib1.dll")
            set(codec_copy COMMAND "${CMAKE_COMMAND}" -E copy "${codec_dep}" "${out}/zlib1.dll")
        endif()
        string(REGEX REPLACE "-builtin$" "" _ds_expected "${variant}")
        add_test(NAME wine_xcrdapi_${variant}
                 COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_ds_src}/expected-${_ds_expected}.txt" "${out}/ds_${variant}.exe")
        list(APPEND _ds_tests wine_xcrdapi_${variant})
    endif()
    add_custom_command(
        OUTPUT "${out}/ds_${variant}.exe"
        BYPRODUCTS "${out}/XCRDAPI.dll" ${codec_output}
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${out}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_ds_dll}" "${out}/XCRDAPI.dll"
        ${codec_copy}
        COMMAND ${_rt_cc} ${flags} -o "${out}/ds_${variant}.exe" "${src}"
                "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS ${codec_dep} "${src}" "${_rt_src}/tls/common.h" "${_ds_dll}" "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture xcrdapi/ds_${variant}.exe"
        VERBATIM)
    list(APPEND _ds_outputs "${out}/ds_${variant}.exe")
endforeach()
# Physical-page destinations (option bit 21, boot t1-tiling): XCRDAPI.dll writes into xmem.dll's
# physical pages by number. Control: the same requests without bit 21 never reach the pages.
foreach(variant pages pages-control)
    set(out "${_ds_out}/${variant}")
    set(flags)
    if(variant STREQUAL "pages-control")
        set(flags -DCONTROL_PLAIN)
    endif()
    add_custom_command(
        OUTPUT "${out}/ds_${variant}.exe"
        BYPRODUCTS "${out}/XCRDAPI.dll" "${out}/xmem.dll"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${out}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_ds_dll}" "${out}/XCRDAPI.dll"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_xm_dll}/xmem.dll" "${out}/xmem.dll"
        COMMAND ${_rt_cc} ${flags} -o "${out}/ds_${variant}.exe" "${_ds_src}/pages_test.c"
                "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_ds_src}/pages_test.c" "${_rt_src}/tls/common.h" "${_ds_dll}" "${_xm_dll}/xmem.dll"
                "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib"
        COMMENT "Runtime fixture xcrdapi/ds_${variant}.exe"
        VERBATIM)
    list(APPEND _ds_outputs "${out}/ds_${variant}.exe")
endforeach()
add_test(NAME wine_xcrdapi_physical_pages
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_ds_src}/expected-pages.txt"
                 "${_ds_out}/pages/ds_pages.exe")
add_test(NAME wine_xcrdapi_physical_pages_control_plain
         COMMAND "${_run_wine}" "${_wine_prefix}" 1 - "${_ds_out}/pages-control/ds_pages-control.exe")
list(APPEND _ds_tests wine_xcrdapi_physical_pages wine_xcrdapi_physical_pages_control_plain)
# Block codec (BCPack) modes, options bits 1..4 (RAI-16): refused while no decoder is linked; the
# DLL's test-only identity codec (XCRDAPI_TEST_BLOCK_CODEC=identity) checks the decode path.
add_custom_command(
    OUTPUT "${_ds_out}/block/ds_block.exe"
    BYPRODUCTS "${_ds_out}/block/XCRDAPI.dll" "${_ds_out}/block/xmem.dll"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ds_out}/block"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_ds_dll}" "${_ds_out}/block/XCRDAPI.dll"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_xm_dll}/xmem.dll" "${_ds_out}/block/xmem.dll"
    COMMAND ${_rt_cc} -o "${_ds_out}/block/ds_block.exe" "${_ds_src}/block_codec_test.c"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_ds_src}/block_codec_test.c" "${_rt_src}/tls/common.h" "${_ds_dll}" "${_xm_dll}/xmem.dll"
            "${_xm_dll}/xmem.lib" "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture xcrdapi/ds_block.exe"
    VERBATIM)
list(APPEND _ds_outputs "${_ds_out}/block/ds_block.exe")
add_test(NAME wine_xcrdapi_block_codec_refused
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_ds_src}/expected-block-codec-refused.txt"
                 "${_ds_out}/block/ds_block.exe")
add_test(NAME wine_xcrdapi_block_codec_identity
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_ds_src}/expected-block-codec-identity.txt"
                 "${_ds_out}/block/ds_block.exe")
list(APPEND _ds_tests wine_xcrdapi_block_codec_refused wine_xcrdapi_block_codec_identity)
add_custom_target(xcrdapi_fixtures ALL DEPENDS ${_ds_outputs})
add_dependencies(xcrdapi_fixtures xcrdapi_dll xmem_dll)
add_test(NAME wine_xcrdapi_factory
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_ds_src}/expected-ds-pass.txt"
                 "${_ds_out}/test/ds_test.exe")
add_test(NAME wine_xcrdapi_unknown_iid_stops
         COMMAND "${_run_wine}" "${_wine_prefix}" ${HARNESS_STUB_EXIT_CODE}
                 "${_ds_src}/expected-ds-unknown.txt" "${_ds_out}/unknown/ds_unknown.exe"
                 "harness-stub: XCRDAPI.dll!DStorageGetFactory called (unimplemented)")
set_tests_properties(${_ds_tests} PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(${_ds_tests} PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()
set_tests_properties(wine_xcrdapi_block_codec_identity PROPERTIES
                     ENVIRONMENT "XCRDAPI_TEST_BLOCK_CODEC=identity;HARNESS_PE_WINE=${HARNESS_PE_WINE}")

# --- Our d3d12_xs.dll (libs/runtime/d3d12_xs), through Wine's Vulkan to the host GPU -------
set(_d3_out "${_rt_out}/d3d12_xs")
set(_d3_dll "${CMAKE_BINARY_DIR}/runtime/d3d12_xs/d3d12_xs.dll")
add_custom_command(
    OUTPUT "${_d3_out}/d3d_test.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_d3_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_d3_out}/d3d12_xs.dll"
    COMMAND ${_rt_cc} -o "${_d3_out}/d3d_test.exe" "${_rt_src}/d3d12_xs/d3d_test.c"
            "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_rt_src}/d3d12_xs/d3d_test.c" "${_rt_src}/tls/common.h" "${_d3_dll}" "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture d3d12_xs/d3d_test.exe"
    VERBATIM)
add_custom_target(d3d12_xs_fixtures ALL DEPENDS "${_d3_out}/d3d_test.exe")
add_dependencies(d3d12_xs_fixtures d3d12_xs_dll)
add_test(NAME wine_d3d12_xs_device
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/d3d12_xs/expected-d3d-pass.txt"
                 "${_d3_out}/d3d_test.exe" "d3d12_xs.dll: vulkan: ready")
set_tests_properties(wine_d3d12_xs_device PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_d3d12_xs_device PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# T2: the d3d12_xs test under the Khronos validation layer; the fault-injected DLL is the
# negative control (the layer must report its barrier into a closed list).
set(_d3c_out "${_rt_out}/d3d12_xs-control")
set(_d3c_dll "${CMAKE_BINARY_DIR}/runtime/d3d12_xs-fault/d3d12_xs.dll")
add_custom_command(
    OUTPUT "${_d3c_out}/d3d_test.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_d3c_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_d3c_dll}" "${_d3c_out}/d3d12_xs.dll"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_out}/d3d_test.exe" "${_d3c_out}/d3d_test.exe"
    DEPENDS "${_d3_out}/d3d_test.exe" "${_d3c_dll}"
    COMMENT "Runtime fixture d3d12_xs-control (fault-injected DLL)"
    VERBATIM)
add_custom_target(d3d12_xs_control_fixture ALL DEPENDS "${_d3c_out}/d3d_test.exe")
add_dependencies(d3d12_xs_control_fixture d3d12_xs_fixtures d3d12_xs_dll)
set(_vkval "${CMAKE_SOURCE_DIR}/tests/runtime/run_wine_vk_validation.sh")
add_test(NAME wine_d3d12_xs_vk_validation_clean
         COMMAND "${_vkval}" "${_wine_prefix}" clean "${_d3_out}/d3d_test.exe")
add_test(NAME wine_d3d12_xs_vk_validation_control_reports
         COMMAND "${_vkval}" "${_wine_prefix}" errors "${_d3c_out}/d3d_test.exe")
set_tests_properties(wine_d3d12_xs_vk_validation_clean wine_d3d12_xs_vk_validation_control_reports
                     PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_d3d12_xs_vk_validation_clean wine_d3d12_xs_vk_validation_control_reports
                         PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# T4 negative control: the same test built without the copy must fail (exit 1).
add_custom_command(
    OUTPUT "${_d3_out}/d3d_t4_control.exe"
    COMMAND ${_rt_cc} -DT4_CONTROL_NO_COPY -o "${_d3_out}/d3d_t4_control.exe"
            "${_rt_src}/d3d12_xs/d3d_test.c" "${_rt_out}/kernel32.lib" -Wl,/entry:start
            -Wl,/subsystem:console
    DEPENDS "${_rt_src}/d3d12_xs/d3d_test.c" "${_rt_src}/tls/common.h" "${_d3_out}/d3d_test.exe"
            "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture d3d12_xs/d3d_t4_control.exe"
    VERBATIM)
add_custom_target(d3d12_xs_t4_control ALL DEPENDS "${_d3_out}/d3d_t4_control.exe")
add_dependencies(d3d12_xs_t4_control d3d12_xs_fixtures)
add_test(NAME wine_d3d12_xs_t4_control_no_copy_fails
         COMMAND "${_run_wine}" "${_wine_prefix}" fail-verdict - "${_d3_out}/d3d_t4_control.exe")
set_tests_properties(wine_d3d12_xs_t4_control_no_copy_fails PROPERTIES SKIP_RETURN_CODE 77
                     RESOURCE_LOCK wineprefix TIMEOUT 600)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_d3d12_xs_t4_control_no_copy_fails PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# --- xshader.dll (libs/shader/pe, MinGW-w64) called from freestanding clang PE code -------------
if(HARNESS_HAVE_XSHADER_DLL)
    set(_xs_out "${_rt_out}/xshader")
    add_custom_command(
        OUTPUT "${_xs_out}/xsh_test.exe"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xs_out}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${HARNESS_XSHADER_DLL}" "${_xs_out}/xshader.dll"
        COMMAND ${_rt_cc} -o "${_xs_out}/xsh_test.exe" "${_rt_src}/xshader/xsh_test.c"
                "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_rt_src}/xshader/xsh_test.c" "${_rt_src}/tls/common.h" "${_rt_out}/kernel32.lib"
                "${HARNESS_XSHADER_DLL}" xshader_pe
        COMMENT "Runtime fixture xshader/xsh_test.exe"
        VERBATIM)
    add_custom_target(xshader_fixtures ALL DEPENDS "${_xs_out}/xsh_test.exe")
    add_test(NAME wine_xshader_abi
             COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/xshader/expected-xsh-abi.txt"
                     "${_xs_out}/xsh_test.exe")
    set_tests_properties(wine_xshader_abi PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 300)
    if(HARNESS_SHADER_CORPUS_DIR)
        add_test(NAME wine_xshader_differential
                 COMMAND "${CMAKE_SOURCE_DIR}/tests/runtime/run_xshader_diff.sh" "${_wine_prefix}"
                         "${_xs_out}/xsh_test.exe" $<TARGET_FILE:shader-translate>
                         "${HARNESS_SHADER_CORPUS_DIR}" "${CMAKE_BINARY_DIR}/tmp/xshader-diff")
        set_tests_properties(wine_xshader_differential PROPERTIES SKIP_RETURN_CODE 77
                             RESOURCE_LOCK wineprefix TIMEOUT 900)
    endif()
    if(HARNESS_PE_WINE)
        set_tests_properties(wine_xshader_abi PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
        if(HARNESS_SHADER_CORPUS_DIR)
            set_tests_properties(wine_xshader_differential PROPERTIES
                                 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
        endif()
    endif()
endif()

# --- End-to-end compute through d3d12_xs + xshader (corpus shader PrefixSum64) ---------------
if(HARNESS_HAVE_XSHADER_DLL)
    set(_ct_out "${_rt_out}/d3d12_xs-compute")
    add_custom_command(
        OUTPUT "${_ct_out}/compute_test.exe"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ct_out}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_ct_out}/d3d12_xs.dll"
        COMMAND "${CMAKE_COMMAND}" -E copy "${HARNESS_XSHADER_DLL}" "${_ct_out}/xshader.dll"
        COMMAND ${_rt_cc} -o "${_ct_out}/compute_test.exe" "${_rt_src}/d3d12_xs/compute_test.c"
                "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${_rt_src}/d3d12_xs/compute_test.c" "${_rt_src}/tls/common.h" "${_d3_dll}"
                "${HARNESS_XSHADER_DLL}" "${_rt_out}/kernel32.lib" xshader_pe
        COMMENT "Runtime fixture d3d12_xs-compute/compute_test.exe"
        VERBATIM)
    add_custom_target(d3d12_xs_compute_fixture ALL DEPENDS "${_ct_out}/compute_test.exe")
    add_dependencies(d3d12_xs_compute_fixture d3d12_xs_dll)
    if(HARNESS_SHADER_CORPUS_DIR)
        # prefix: PrefixSum64 (root descriptors); va: raw guest addresses read by the shader.
        foreach(_ct IN ITEMS "prefix_sum:prefix:e7dfe3c0cd5384dd" "va_table:va:7e11ebce8a5bb02c")
            string(REPLACE ":" ";" _ct "${_ct}")
            list(GET _ct 0 _ct_name)
            list(GET _ct 1 _ct_scenario)
            list(GET _ct 2 _ct_hash)
            add_test(NAME wine_d3d12_xs_compute_${_ct_name}
                     COMMAND "${CMAKE_SOURCE_DIR}/tests/runtime/run_compute_test.sh" "${_wine_prefix}"
                             "${_ct_out}/compute_test.exe" "${HARNESS_SHADER_CORPUS_DIR}/cs-${_ct_hash}.bin"
                             ${_ct_scenario})
            set_tests_properties(wine_d3d12_xs_compute_${_ct_name} PROPERTIES SKIP_RETURN_CODE 77
                                 RESOURCE_LOCK wineprefix TIMEOUT 600)
            if(HARNESS_PE_WINE)
                set_tests_properties(wine_d3d12_xs_compute_${_ct_name} PROPERTIES
                                     ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
            endif()
        endforeach()
    endif()
endif()

# --- Our xg_xs.dll (libs/runtime/xg): COM ownership and argument checks ----------------------
set(_xgx_out "${_rt_out}/xg")
set(_xgx_dll "${CMAKE_BINARY_DIR}/runtime/xg/xg_xs.dll")
add_custom_command(
    OUTPUT "${_xgx_out}/xg_test.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_xgx_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_xgx_dll}" "${_xgx_out}/xg_xs.dll"
    COMMAND ${_rt_cc} -o "${_xgx_out}/xg_test.exe" "${_rt_src}/xg/xg_test.c" "${_rt_out}/kernel32.lib"
            -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_rt_src}/xg/xg_test.c" "${_rt_src}/tls/common.h" "${_xgx_dll}" "${_rt_out}/kernel32.lib"
    COMMENT "Runtime fixture xg/xg_test.exe"
    VERBATIM)
add_custom_target(xg_fixture ALL DEPENDS "${_xgx_out}/xg_test.exe")
add_dependencies(xg_fixture xg_dll)
add_test(NAME wine_xg_com_ownership
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/xg/expected-xg-pass.txt" "${_xgx_out}/xg_test.exe")
set_tests_properties(wine_xg_com_ownership PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_xg_com_ownership PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# Pending GPU lifetime regression, using only synthetic buffers and CPU-gated execution.
set(_life_out "${_rt_out}/d3d12_xs-lifetime")
add_custom_command(
    OUTPUT "${_life_out}/lifetime_test.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_life_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_life_out}/d3d12_xs.dll"
    COMMAND ${_rt_cc} -o "${_life_out}/lifetime_test.exe"
            "${_rt_src}/d3d12_xs/lifetime_test.c" "${_rt_out}/kernel32.lib"
            -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_rt_src}/d3d12_xs/lifetime_test.c" "${_rt_src}/tls/common.h"
            "${_d3_dll}" "${_rt_out}/kernel32.lib"
    VERBATIM)
add_custom_target(d3d12_xs_lifetime_fixture ALL DEPENDS "${_life_out}/lifetime_test.exe")
add_dependencies(d3d12_xs_lifetime_fixture d3d12_xs_dll)
add_test(NAME wine_d3d12_xs_lifetime
         COMMAND "${_run_wine}" "${_wine_prefix}" 0
                 "${_rt_src}/d3d12_xs/expected-lifetime.txt" "${_life_out}/lifetime_test.exe")
add_test(NAME wine_d3d12_xs_lifetime_validation
         COMMAND "${_vkval}" "${_wine_prefix}" clean "${_life_out}/lifetime_test.exe")
set_tests_properties(wine_d3d12_xs_lifetime wine_d3d12_xs_lifetime_validation PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 120)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_d3d12_xs_lifetime wine_d3d12_xs_lifetime_validation PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# Allocation-wide import, alias ownership and GPU address resolution, synthetic memory only.
set(_allocation_out "${_rt_out}/d3d12_xs-allocation")
add_custom_command(
    OUTPUT "${_allocation_out}/allocation_test.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_allocation_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_allocation_out}/d3d12_xs.dll"
    COMMAND ${_rt_cc} -o "${_allocation_out}/allocation_test.exe"
            "${_rt_src}/d3d12_xs/allocation_test.c" "${_rt_out}/kernel32.lib"
            -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_rt_src}/d3d12_xs/allocation_test.c" "${_rt_src}/tls/common.h"
            "${_d3_dll}" "${_rt_out}/kernel32.lib" VERBATIM)
add_custom_target(d3d12_xs_allocation_fixture ALL DEPENDS "${_allocation_out}/allocation_test.exe")
add_dependencies(d3d12_xs_allocation_fixture d3d12_xs_dll)
add_test(NAME wine_d3d12_xs_allocation
         COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/d3d12_xs/expected-allocation.txt"
                 "${_allocation_out}/allocation_test.exe")
add_test(NAME wine_d3d12_xs_allocation_validation
         COMMAND "${_vkval}" "${_wine_prefix}" clean "${_allocation_out}/allocation_test.exe")
set_tests_properties(wine_d3d12_xs_allocation wine_d3d12_xs_allocation_validation PROPERTIES
                     SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 120)
if(HARNESS_PE_WINE)
    set_tests_properties(wine_d3d12_xs_allocation wine_d3d12_xs_allocation_validation PROPERTIES
                         ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

find_program(HARNESS_DXC dxc)
if(HARNESS_DXC AND HARNESS_HAVE_XSHADER_DLL)
    set(_table_out "${_rt_out}/d3d12_xs-table")
    add_custom_command(
        OUTPUT "${_table_out}/table_shader.h"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_table_out}"
        COMMAND "${HARNESS_DXC}" -T cs_6_0 -E main -Fh "${_table_out}/table_shader.h" -Vn table_cs
                "${_rt_src}/d3d12_xs/table.hlsl"
        DEPENDS "${_rt_src}/d3d12_xs/table.hlsl" VERBATIM)
    foreach(variant test control)
        set(flags)
        if(variant STREQUAL "control")
            set(flags -DTABLE_CONTROL_WRONG_SLOT)
        endif()
        add_custom_command(
            OUTPUT "${_table_out}/table_${variant}.exe"
            COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_table_out}/d3d12_xs.dll"
            COMMAND "${CMAKE_COMMAND}" -E copy "${HARNESS_XSHADER_DLL}" "${_table_out}/xshader.dll"
            COMMAND ${_rt_cc} ${flags} -I "${_table_out}" -o "${_table_out}/table_${variant}.exe"
                    "${_rt_src}/d3d12_xs/table_test.c" "${_rt_out}/kernel32.lib"
                    -Wl,/entry:start -Wl,/subsystem:console
            DEPENDS "${_rt_src}/d3d12_xs/table_test.c" "${_rt_src}/tls/common.h"
                    "${_table_out}/table_shader.h" "${_rt_out}/kernel32.lib" "${_d3_dll}"
                    "${HARNESS_XSHADER_DLL}" xshader_pe VERBATIM)
    endforeach()
    add_custom_target(d3d12_xs_table_fixture ALL DEPENDS "${_table_out}/table_test.exe" "${_table_out}/table_control.exe")
    add_dependencies(d3d12_xs_table_fixture d3d12_xs_dll)
    add_test(NAME wine_d3d12_xs_table
             COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/d3d12_xs/expected-table.txt"
                     "${_table_out}/table_test.exe")
    add_test(NAME wine_d3d12_xs_table_control
             COMMAND "${_run_wine}" "${_wine_prefix}" fail-verdict - "${_table_out}/table_control.exe")
    add_test(NAME wine_d3d12_xs_table_validation
             COMMAND "${_vkval}" "${_wine_prefix}" clean "${_table_out}/table_test.exe")
    set_tests_properties(wine_d3d12_xs_table wine_d3d12_xs_table_control wine_d3d12_xs_table_validation
                         PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 120)
    if(HARNESS_PE_WINE)
        set_tests_properties(wine_d3d12_xs_table wine_d3d12_xs_table_control wine_d3d12_xs_table_validation
                             PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    endif()
endif()

if(HARNESS_DXC AND HARNESS_HAVE_XSHADER_DLL)
    set(_present_out "${_rt_out}/d3d12_xs-present")
    add_custom_command(
        OUTPUT "${_present_out}/table_shader.h"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_present_out}"
        COMMAND "${HARNESS_DXC}" -T cs_6_0 -E main -DSYNTHETIC_FRAME=1
                -Fh "${_present_out}/table_shader.h" -Vn table_cs "${_rt_src}/d3d12_xs/table.hlsl"
        DEPENDS "${_rt_src}/d3d12_xs/table.hlsl" VERBATIM)
    foreach(variant test control)
        set(flags -DTABLE_PRESENT)
        if(variant STREQUAL "control")
            list(APPEND flags -DTABLE_CONTROL_WRONG_SLOT)
        endif()
        add_custom_command(
            OUTPUT "${_present_out}/present_${variant}.exe"
            COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_present_out}/d3d12_xs.dll"
            COMMAND "${CMAKE_COMMAND}" -E copy "${HARNESS_XSHADER_DLL}" "${_present_out}/xshader.dll"
            COMMAND ${_rt_cc} ${flags} -I "${_present_out}" -o "${_present_out}/present_${variant}.exe"
                    "${_rt_src}/d3d12_xs/table_test.c" "${_rt_out}/kernel32.lib"
                    -Wl,/entry:start -Wl,/subsystem:console
            DEPENDS "${_rt_src}/d3d12_xs/table_test.c" "${_rt_src}/tls/common.h"
                    "${_present_out}/table_shader.h" "${_rt_out}/kernel32.lib" "${_d3_dll}"
                    "${HARNESS_XSHADER_DLL}" xshader_pe VERBATIM)
    endforeach()
    add_custom_target(d3d12_xs_present_fixture ALL DEPENDS "${_present_out}/present_test.exe" "${_present_out}/present_control.exe")
    add_dependencies(d3d12_xs_present_fixture d3d12_xs_dll)
    add_test(NAME wine_d3d12_xs_present
             COMMAND "${_run_wine}" "${_wine_prefix}" 0 "${_rt_src}/d3d12_xs/expected-present.txt"
                     "${_present_out}/present_test.exe")
    add_test(NAME wine_d3d12_xs_present_control
             COMMAND "${_run_wine}" "${_wine_prefix}" fail-verdict - "${_present_out}/present_control.exe")
    add_test(NAME wine_d3d12_xs_present_validation
             COMMAND "${_vkval}" "${_wine_prefix}" clean "${_present_out}/present_test.exe")
    set_tests_properties(wine_d3d12_xs_present wine_d3d12_xs_present_control wine_d3d12_xs_present_validation
                         PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 120)
    if(HARNESS_PE_WINE)
        set_tests_properties(wine_d3d12_xs_present wine_d3d12_xs_present_control wine_d3d12_xs_present_validation
                             PROPERTIES ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    endif()
endif()

# Generic graphics bridge: own validated SPIR-V and a deterministic full-image oracle.
find_program(HARNESS_GLSLANG glslangValidator)
find_program(HARNESS_SPIRV_VAL spirv-val)
if(HARNESS_GLSLANG AND HARNESS_SPIRV_VAL)
    set(_gfx_out "${_rt_out}/d3d12_xs-graphics")
    set(_gfx_include "${CMAKE_SOURCE_DIR}/libs/runtime/d3d12_xs/include")
    foreach(stage vert frag)
        add_custom_command(OUTPUT "${_gfx_out}/geometry_${stage}.h"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_gfx_out}"
            COMMAND "${HARNESS_GLSLANG}" -V --target-env vulkan1.3 -o "${_gfx_out}/geometry.${stage}.spv" "${_rt_src}/d3d12_xs/geometry.${stage}"
            COMMAND "${HARNESS_SPIRV_VAL}" --target-env vulkan1.3 "${_gfx_out}/geometry.${stage}.spv"
            COMMAND "${HARNESS_GLSLANG}" -V --target-env vulkan1.3 --vn "geometry_${stage}" -o "${_gfx_out}/geometry_${stage}.h" "${_rt_src}/d3d12_xs/geometry.${stage}"
            DEPENDS "${_rt_src}/d3d12_xs/geometry.${stage}" VERBATIM)
    endforeach()
    foreach(variant test draw indexed texture sampler)
        set(_gfx_flags)
        set(_gfx_verdict 0)
        set(_gfx_expected "${_rt_src}/d3d12_xs/expected-graphics.txt")
        if(NOT variant STREQUAL "test")
            string(TOUPPER "${variant}" _gfx_fault)
            set(_gfx_flags "-DGRAPHICS_CONTROL_${_gfx_fault}")
            set(_gfx_verdict fail-verdict)
            set(_gfx_expected -)
        endif()
        add_custom_command(OUTPUT "${_gfx_out}/graphics_${variant}.exe"
            COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_gfx_out}/d3d12_xs.dll"
            COMMAND ${_rt_cc} ${_gfx_flags} -I "${_gfx_out}" -I "${_gfx_include}"
                    -o "${_gfx_out}/graphics_${variant}.exe" "${_rt_src}/d3d12_xs/graphics_test.c"
                    "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
            DEPENDS "${_rt_src}/d3d12_xs/graphics_test.c" "${_gfx_include}/xruntime_graphics.h"
                    "${_rt_src}/tls/common.h" "${_gfx_out}/geometry_vert.h" "${_gfx_out}/geometry_frag.h"
                    "${_rt_out}/kernel32.lib" "${_d3_dll}" VERBATIM)
        list(APPEND _gfx_outputs "${_gfx_out}/graphics_${variant}.exe")
        add_test(NAME wine_d3d12_xs_graphics_${variant}
            COMMAND "${_run_wine}" "${_wine_prefix}" "${_gfx_verdict}" "${_gfx_expected}" "${_gfx_out}/graphics_${variant}.exe")
        set_tests_properties(wine_d3d12_xs_graphics_${variant} PROPERTIES
            SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 120
            ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    endforeach()
    add_custom_target(d3d12_xs_graphics_fixture ALL DEPENDS ${_gfx_outputs})
    add_dependencies(d3d12_xs_graphics_fixture d3d12_xs_dll)
    add_test(NAME wine_d3d12_xs_graphics_validation
        COMMAND "${_vkval}" "${_wine_prefix}" clean "${_gfx_out}/graphics_test.exe")
    set_tests_properties(wine_d3d12_xs_graphics_validation PROPERTIES SKIP_RETURN_CODE 77
        RESOURCE_LOCK wineprefix TIMEOUT 120 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# An external IUnknown owner supplies borrowed mapping lifetime through GPU retirement.
set(_owner_out "${_rt_out}/d3d12_xs-owner")
add_custom_command(OUTPUT "${_owner_out}/owner_test.exe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_owner_out}"
    COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_owner_out}/d3d12_xs.dll"
    COMMAND ${_rt_cc} -DALLOCATION_OWNER -I "${CMAKE_SOURCE_DIR}/libs/runtime/d3d12_xs/include"
            -o "${_owner_out}/owner_test.exe" "${_rt_src}/d3d12_xs/allocation_test.c"
            "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
    DEPENDS "${_rt_src}/d3d12_xs/allocation_test.c" "${_rt_src}/tls/common.h"
            "${CMAKE_SOURCE_DIR}/libs/runtime/d3d12_xs/include/xruntime_memory.h"
            "${_rt_out}/kernel32.lib" "${_d3_dll}" VERBATIM)
add_custom_target(d3d12_xs_owner_fixture ALL DEPENDS "${_owner_out}/owner_test.exe")
add_dependencies(d3d12_xs_owner_fixture d3d12_xs_dll)
add_test(NAME wine_d3d12_xs_allocation_owner COMMAND "${_run_wine}" "${_wine_prefix}" 0
    "${_rt_src}/d3d12_xs/expected-owner.txt" "${_owner_out}/owner_test.exe")
add_test(NAME wine_d3d12_xs_allocation_owner_validation COMMAND "${_vkval}" "${_wine_prefix}"
    clean "${_owner_out}/owner_test.exe")
set_tests_properties(wine_d3d12_xs_allocation_owner wine_d3d12_xs_allocation_owner_validation
    PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix TIMEOUT 120
    ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")

# DXC -> xshader -> device slot 86 -> slot 25 -> Draw/DrawIndexed -> GPU pixel oracle/WSI.
if(HARNESS_DXC AND HARNESS_HAVE_XSHADER_DLL AND HARNESS_GLSLANG AND HARNESS_SPIRV_VAL)
    set(_stream_out "${_rt_out}/d3d12_xs-stream")
    foreach(stage vertex fragment)
        if(stage STREQUAL "vertex")
            set(_sm vs_6_0)
            set(_shader_name dxil_vs)
        else()
            set(_sm ps_6_0)
            set(_shader_name dxil_ps)
        endif()
        add_custom_command(OUTPUT "${_stream_out}/dxil_${stage}.h"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_stream_out}"
            COMMAND "${HARNESS_DXC}" -T "${_sm}" -E "${stage}_main" -Fh "${_stream_out}/dxil_${stage}.h"
                    -Vn "${_shader_name}" "${_rt_src}/d3d12_xs/geometry.hlsl"
            DEPENDS "${_rt_src}/d3d12_xs/geometry.hlsl" VERBATIM)
    endforeach()
    add_custom_command(OUTPUT "${_stream_out}/dxil_vertex_resource.h"
        COMMAND "${HARNESS_DXC}" -T vs_6_0 -E vertex_main -DVS_RESOURCE=1
            -Fh "${_stream_out}/dxil_vertex_resource.h" -Vn dxil_vs_resource "${_rt_src}/d3d12_xs/geometry.hlsl"
        DEPENDS "${_rt_src}/d3d12_xs/geometry.hlsl" "${_stream_out}/dxil_vertex.h" VERBATIM)
    foreach(variant test texture)
        set(_stream_flags -DGRAPHICS_STREAM)
        set(_stream_verdict 0)
        set(_stream_expected "${_rt_src}/d3d12_xs/expected-stream.txt")
        if(variant STREQUAL "texture")
            list(APPEND _stream_flags -DGRAPHICS_CONTROL_TEXTURE)
            set(_stream_verdict fail-verdict)
            set(_stream_expected -)
        endif()
        add_custom_command(OUTPUT "${_stream_out}/stream_${variant}.exe"
            COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_stream_out}/d3d12_xs.dll"
            COMMAND "${CMAKE_COMMAND}" -E copy "${HARNESS_XSHADER_DLL}" "${_stream_out}/xshader.dll"
            COMMAND ${_rt_cc} ${_stream_flags} -I "${_gfx_out}" -I "${_stream_out}" -I "${_gfx_include}"
                    -o "${_stream_out}/stream_${variant}.exe" "${_rt_src}/d3d12_xs/graphics_test.c"
                    "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
            DEPENDS "${_rt_src}/d3d12_xs/graphics_test.c" "${_rt_src}/d3d12_xs/stream_fixture.h"
                    "${_stream_out}/dxil_vertex.h" "${_stream_out}/dxil_fragment.h" "${_stream_out}/dxil_vertex_resource.h"
                    "${_gfx_out}/geometry_vert.h" "${_gfx_out}/geometry_frag.h"
                    "${_gfx_include}/xruntime_graphics.h" "${_rt_src}/tls/common.h"
                    "${_rt_out}/kernel32.lib" "${_d3_dll}" "${HARNESS_XSHADER_DLL}" xshader_pe VERBATIM)
        list(APPEND _stream_outputs "${_stream_out}/stream_${variant}.exe")
        add_test(NAME wine_d3d12_xs_stream_${variant} COMMAND "${_run_wine}" "${_wine_prefix}"
            "${_stream_verdict}" "${_stream_expected}" "${_stream_out}/stream_${variant}.exe")
        set_tests_properties(wine_d3d12_xs_stream_${variant} PROPERTIES SKIP_RETURN_CODE 77
            RESOURCE_LOCK wineprefix TIMEOUT 120 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    endforeach()
    add_custom_target(d3d12_xs_stream_fixture ALL DEPENDS ${_stream_outputs})
    add_dependencies(d3d12_xs_stream_fixture d3d12_xs_dll)
    add_test(NAME wine_d3d12_xs_stream_validation COMMAND "${_vkval}" "${_wine_prefix}"
        clean "${_stream_out}/stream_test.exe")
    set_tests_properties(wine_d3d12_xs_stream_validation PROPERTIES SKIP_RETURN_CODE 77
        RESOURCE_LOCK wineprefix TIMEOUT 120 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

# RDNA2 draw through the normal submission path (synthetic shaders in the title's ABI, exact CPU
# oracle, negative controls for missing / uncommitted descriptor memory).
find_program(HARNESS_LLVM_MC NAMES llvm-mc-19 llvm-mc)
find_program(HARNESS_LLVM_OBJCOPY NAMES llvm-objcopy-19 llvm-objcopy)
find_program(HARNESS_PYTHON3 NAMES python3)
if(HARNESS_LLVM_MC AND HARNESS_LLVM_OBJCOPY AND HARNESS_PYTHON3 AND HARNESS_HAVE_XSHADER_DLL)
    set(_rd_out "${_rt_out}/d3d12_xs-rdna")
    set(_rd_src "${_rt_src}/d3d12_xs")
    set(_rd_cmds)
    foreach(st vs ps tex_ps multi_ps arr_ps sgpr_ps vol_ps)
        add_custom_command(OUTPUT "${_rd_out}/rdna_${st}.bin"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${_rd_out}"
            COMMAND "${HARNESS_LLVM_MC}" -triple=amdgcn -mcpu=gfx1030 -mattr=+wavefrontsize64 -filetype=obj
                    "${_rd_src}/rdna_draw_${st}.s" -o "${_rd_out}/rdna_${st}.o"
            COMMAND "${HARNESS_LLVM_OBJCOPY}" -O binary --only-section=.text "${_rd_out}/rdna_${st}.o" "${_rd_out}/rdna_${st}.bin"
            DEPENDS "${_rd_src}/rdna_draw_${st}.s" VERBATIM)
    endforeach()
    add_custom_command(OUTPUT "${_rd_out}/rdna_bytes.h"
        COMMAND "${HARNESS_PYTHON3}" -I "${CMAKE_SOURCE_DIR}/tests/runtime/rdna_bytes_h.py" "${_rd_out}/rdna_bytes.h" "${_rd_out}"
        DEPENDS "${_rd_out}/rdna_vs.bin" "${_rd_out}/rdna_ps.bin" "${_rd_out}/rdna_tex_ps.bin"
                "${_rd_out}/rdna_multi_ps.bin" "${_rd_out}/rdna_arr_ps.bin" "${_rd_out}/rdna_sgpr_ps.bin"
                "${_rd_out}/rdna_vol_ps.bin"
                "${CMAKE_SOURCE_DIR}/tests/runtime/rdna_bytes_h.py" VERBATIM)
    set(_rd_outputs)
    foreach(variant test control texture_control depth_control)
        set(_rd_flags)
        set(_rd_verdict 0)
        set(_rd_expected "${_rd_src}/expected-rdna-draw.txt")
        if(variant STREQUAL "control")
            set(_rd_flags -DRDNA_CONTROL_WRONG_CB)
            set(_rd_verdict fail-verdict)
            set(_rd_expected -)
        endif()
        if(variant STREQUAL "texture_control")
            set(_rd_flags -DRDNA_CONTROL_TEXTURE)
            set(_rd_verdict fail-verdict)
            set(_rd_expected -)
        endif()
        if(variant STREQUAL "depth_control")
            set(_rd_flags -DRDNA_CONTROL_DEPTH_STENCIL)
            set(_rd_verdict fail-verdict)
            set(_rd_expected -)
        endif()
        add_custom_command(OUTPUT "${_rd_out}/rdna_draw_${variant}.exe"
            COMMAND "${CMAKE_COMMAND}" -E copy "${_d3_dll}" "${_rd_out}/d3d12_xs.dll"
            COMMAND "${CMAKE_COMMAND}" -E copy "${HARNESS_XSHADER_DLL}" "${_rd_out}/xshader.dll"
            COMMAND ${_rt_cc} ${_rd_flags} -I "${_rd_out}" -o "${_rd_out}/rdna_draw_${variant}.exe"
                    "${_rd_src}/rdna_draw_test.c" "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
            DEPENDS "${_rd_src}/rdna_draw_test.c" "${_rd_out}/rdna_bytes.h" "${_rt_src}/tls/common.h"
                    "${_rt_out}/kernel32.lib" "${_d3_dll}" "${HARNESS_XSHADER_DLL}" xshader_pe VERBATIM)
        list(APPEND _rd_outputs "${_rd_out}/rdna_draw_${variant}.exe")
        add_test(NAME wine_d3d12_xs_rdna_draw_${variant} COMMAND "${_run_wine}" "${_wine_prefix}"
            "${_rd_verdict}" "${_rd_expected}" "${_rd_out}/rdna_draw_${variant}.exe")
        set_tests_properties(wine_d3d12_xs_rdna_draw_${variant} PROPERTIES SKIP_RETURN_CODE 77
            RESOURCE_LOCK wineprefix TIMEOUT 120 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
    endforeach()
    add_custom_target(d3d12_xs_rdna_fixture ALL DEPENDS ${_rd_outputs})
    add_dependencies(d3d12_xs_rdna_fixture d3d12_xs_dll)
    add_test(NAME wine_d3d12_xs_rdna_draw_validation COMMAND "${_vkval}" "${_wine_prefix}" clean
             "${_rd_out}/rdna_draw_test.exe")
    set_tests_properties(wine_d3d12_xs_rdna_draw_validation PROPERTIES SKIP_RETURN_CODE 77
        RESOURCE_LOCK wineprefix TIMEOUT 300 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
endif()

find_program(HARNESS_MINGW_CC NAMES x86_64-w64-mingw32-gcc-posix x86_64-w64-mingw32-gcc)
if(HARNESS_MINGW_CC)
    add_test(NAME sdk_graphics_abi COMMAND "${HARNESS_MINGW_CC}" -std=c11 -c
        "${_rt_src}/d3d12_xs/abi_contract.c" -I "${CMAKE_SOURCE_DIR}/libs/runtime/d3d12_xs/include"
        -o "${_rt_out}/sdk_graphics_abi.o")
endif()
add_test(NAME vk_validation_verdict_control COMMAND "${CMAKE_SOURCE_DIR}/tests/runtime/test_vk_validation_verdict.sh" "${CMAKE_SOURCE_DIR}")
set_tests_properties(vk_validation_verdict_control PROPERTIES SKIP_RETURN_CODE 77)

# Controlled Wine/native loader teardown probe. Leak variants are manual experimental controls.
set(_lifecycle_out "${_rt_out}/vulkan-lifecycle")
foreach(mode clean leak)
    set(_life_flags)
    if(mode STREQUAL "leak")
        set(_life_flags -DPROBE_LEAK)
    endif()
    add_custom_command(OUTPUT "${_lifecycle_out}/${mode}.exe"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_lifecycle_out}"
        COMMAND ${_rt_cc} ${_life_flags} -I "${CMAKE_BINARY_DIR}/runtime/vk-include" -std=c++23
            -o "${_lifecycle_out}/${mode}.exe" "${CMAKE_SOURCE_DIR}/tests/gpu/lifecycle/probe.cpp"
            "${_rt_out}/kernel32.lib" -Wl,/entry:start -Wl,/subsystem:console
        DEPENDS "${CMAKE_SOURCE_DIR}/tests/gpu/lifecycle/probe.cpp" "${_rt_src}/tls/common.h"
                "${_rt_out}/kernel32.lib" VERBATIM)
    list(APPEND _lifecycle_exes "${_lifecycle_out}/${mode}.exe")
endforeach()
add_custom_target(vulkan_lifecycle_fixture ALL DEPENDS ${_lifecycle_exes})
add_test(NAME wine_vulkan_lifecycle_clean COMMAND "${_vkval}" "${_wine_prefix}" clean "${_lifecycle_out}/clean.exe")
set_tests_properties(wine_vulkan_lifecycle_clean PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK wineprefix
    TIMEOUT 60 ENVIRONMENT "HARNESS_PE_WINE=${HARNESS_PE_WINE}")
