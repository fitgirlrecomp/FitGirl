# Builds the PE32+ fixtures in tests/fixtures/pe into ${HARNESS_PE_FIXTURE_DIR}.
# Needs clang (any version with the x86_64-pc-windows-msvc target) and lld-link.

find_program(HARNESS_PE_CLANG NAMES clang-19 clang REQUIRED)
find_program(HARNESS_LLD_LINK NAMES lld-link-19 lld-link)
if(NOT HARNESS_LLD_LINK)
    message(FATAL_ERROR "PE fixtures need lld-link (Debian package lld-19), "
                        "or configure with -DHARNESS_BUILD_TESTS=OFF")
endif()

set(HARNESS_PE_FIXTURE_DIR "${CMAKE_BINARY_DIR}/fixtures/pe")
set(_src "${CMAKE_SOURCE_DIR}/tests/fixtures/pe")
set(_out "${HARNESS_PE_FIXTURE_DIR}")
get_filename_component(_lld_dir "${HARNESS_LLD_LINK}" DIRECTORY)
set(_cc "${HARNESS_PE_CLANG}" --target=x86_64-pc-windows-msvc -fuse-ld=lld
        -nostdlib -ffreestanding -fno-stack-protector -mno-stack-arg-probe -O1 -Wl,/Brepro)

add_custom_command(
    OUTPUT "${_out}/fixlib.dll" "${_out}/fixlib.lib"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}"
    COMMAND ${_cc} -shared -o "${_out}/fixlib.dll" "${_src}/fixlib.c"
            "-Wl,/def:${_src}/fixlib.def" -Wl,/entry:_DllMainCRTStartup
            "-Wl,/implib:${_out}/fixlib.lib"
    DEPENDS "${_src}/fixlib.c" "${_src}/fixlib.def"
    COMMENT "PE fixture fixlib.dll"
    VERBATIM)

add_custom_command(
    OUTPUT "${_out}/fixaux.dll" "${_out}/fixaux.lib"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_out}"
    COMMAND ${_cc} -shared -o "${_out}/fixaux.dll" "${_src}/fixaux.c"
            -Wl,/entry:_DllMainCRTStartup "-Wl,/implib:${_out}/fixaux.lib"
    DEPENDS "${_src}/fixaux.c"
    COMMENT "PE fixture fixaux.dll"
    VERBATIM)

function(build_pe_fixture_exe name)
    get_filename_component(output_dir "${_out}/${name}" DIRECTORY)
    add_custom_command(
        OUTPUT "${_out}/${name}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${output_dir}"
        COMMAND ${_cc} -o "${_out}/${name}" "${_src}/fixexe.c" "${_out}/fixlib.lib"
                "${_out}/fixaux.lib" -Wl,/entry:start -Wl,/subsystem:console
                -Wl,/delayload:fixaux.dll ${ARGN}
        DEPENDS "${_src}/fixexe.c" "${_out}/fixlib.lib" "${_out}/fixaux.lib"
        COMMENT "PE fixture ${name}"
        VERBATIM)
endfunction()

build_pe_fixture_exe(fixexe.exe)
build_pe_fixture_exe(altbase/fixexe.exe -Wl,/base:0x150000000)

add_custom_target(pe_fixtures ALL
    DEPENDS "${_out}/fixexe.exe" "${_out}/altbase/fixexe.exe" "${_out}/fixlib.dll" "${_out}/fixaux.dll")

find_program(HARNESS_LLVM_READOBJ NAMES llvm-readobj-19 llvm-readobj
             HINTS "${_lld_dir}" /usr/lib/llvm-19/bin)

# A fixed EXE and a relocatable DLL share a preferred base so loading both requires a fixup.
set(_runtime "${_out}/runtime")
set(_fixture_base 0x140000000)
foreach(system_lib IN ITEMS kernel32 msvcrt)
    add_custom_command(
        OUTPUT "${_runtime}/${system_lib}.lib"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_runtime}"
        COMMAND "${HARNESS_LLD_LINK}" /lib /machine:x64 "/out:${_runtime}/${system_lib}.lib"
                "/def:${_src}/runtime/${system_lib}.def"
        DEPENDS "${_src}/runtime/${system_lib}.def"
        VERBATIM)
endforeach()
add_custom_command(
    OUTPUT "${_runtime}/layout-fixture.dll" "${_runtime}/layout-fixture.lib"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_runtime}"
    COMMAND ${_cc} -shared -o "${_runtime}/layout-fixture.dll" "${_src}/runtime/layout_fixture.c"
            "-Wl,/base:${_fixture_base}" -Wl,/entry:_DllMainCRTStartup
            "-Wl,/implib:${_runtime}/layout-fixture.lib"
    DEPENDS "${_src}/runtime/layout_fixture.c"
    VERBATIM)
add_custom_command(
    OUTPUT "${_runtime}/layout-probe.exe"
    COMMAND ${_cc} "-DFIXTURE_BASE=${_fixture_base}ULL" "-Wl,/base:${_fixture_base}"
            -Wl,/fixed,/dynamicbase:no,/entry:start,/subsystem:console
            -o "${_runtime}/layout-probe.exe" "${_src}/runtime/layout_probe.c"
            "${_runtime}/layout-fixture.lib" "${_runtime}/kernel32.lib" "${_runtime}/msvcrt.lib"
    DEPENDS "${_src}/runtime/layout_probe.c" "${_runtime}/layout-fixture.lib"
            "${_runtime}/kernel32.lib" "${_runtime}/msvcrt.lib"
    VERBATIM)
add_custom_target(pe_runtime_fixture ALL DEPENDS "${_runtime}/layout-probe.exe")
