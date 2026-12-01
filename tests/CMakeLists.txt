find_package(doctest CONFIG QUIET)
if(doctest_FOUND)
    set(HARNESS_DOCTEST doctest::doctest)
else()
    find_path(DOCTEST_INCLUDE_DIR doctest/doctest.h)
    if(NOT DOCTEST_INCLUDE_DIR)
        message(FATAL_ERROR
            "doctest not found. Install it with: sudo apt install doctest-dev "
            "(or configure with -DHARNESS_BUILD_TESTS=OFF)")
    endif()
    add_library(harness_doctest INTERFACE)
    target_include_directories(harness_doctest SYSTEM INTERFACE "${DOCTEST_INCLUDE_DIR}")
    set(HARNESS_DOCTEST harness_doctest)
endif()

add_executable(harness_tests
    test_main.cpp
    test_json.cpp
    test_stats.cpp
    test_sysfs.cpp
    test_pcie.cpp
    test_process.cpp
    test_record.cpp
    test_topology.cpp
    test_pe.cpp
    test_xmem.cpp
    test_runtime_guid.cpp
    test_apu_heap.cpp
    test_texture_tiling.cpp
    test_page_alias.cpp
    test_rdna_draw_rules.cpp
    test_xg_layout.cpp
    test_shader_container.cpp
    test_texture_layout.cpp
    test_texture_swizzle.cpp
    test_spirv_contract.cpp
    test_va_table.cpp
    test_inflate.cpp
    test_rdna_decode.cpp
    test_rdna_interp.cpp
    test_rdna_workgroup.cpp
    test_rdna_batch1.cpp
    test_rdna_resource.cpp
    test_rdna_descriptors.cpp
    test_gameinput_pad.cpp)

include(${CMAKE_SOURCE_DIR}/cmake/PeFixtures.cmake)
set(HARNESS_PE_WINE "" CACHE FILEPATH "Wine x64 runner for the PE reference runtime tests")
include(${CMAKE_SOURCE_DIR}/cmake/RuntimeFixtures.cmake)

target_link_libraries(harness_tests PRIVATE harness_common topology_core inspector_core shader_rdna
                      harness_loader harness_options xmem_headers acphal_headers runtime_common_headers shader_container
                      ${HARNESS_DOCTEST})
target_compile_definitions(harness_tests PRIVATE
    RDNA_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/gpu/rdna_exec"
    HARNESS_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
    HARNESS_TEST_TMP="${CMAKE_CURRENT_BINARY_DIR}/tmp"
    HARNESS_PE_FIXTURES="${HARNESS_PE_FIXTURE_DIR}")
add_dependencies(harness_tests pe_fixtures)
# The xshader C ABI's older-caller rules, when the translator library is built.
if(TARGET shader_translate)
    target_sources(harness_tests PRIVATE test_shader_c_abi.cpp)
    target_link_libraries(harness_tests PRIVATE shader_translate)
endif()
# Its layout: golden snapshot with the version-bump rule (contract test; header only, always built).
add_subdirectory(contract/xsh_abi)

# The zlib decoder against the system zlib (libz-dev), when present.
find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    target_sources(harness_tests PRIVATE test_inflate_zlib.cpp)
    target_link_libraries(harness_tests PRIVATE ZLIB::ZLIB)
endif()
add_test(NAME harness_tests COMMAND harness_tests)

if(HARNESS_PE_WINE)
    add_test(NAME pe_runtime_layout COMMAND "${HARNESS_PE_WINE}" layout-probe.exe)
    set_tests_properties(pe_runtime_layout PROPERTIES
        WORKING_DIRECTORY "${HARNESS_PE_FIXTURE_DIR}/runtime"
        ENVIRONMENT "WINEPREFIX=${CMAKE_BINARY_DIR}/pe-test-prefix;WINEDEBUG=-all;WINEDLLOVERRIDES=winemenubuilder.exe=d"
        RESOURCE_LOCK wineprefix TIMEOUT 120)
endif()

# Independent cross-check of the PE inventory against llvm-readobj on the fixtures.
find_package(Python3 COMPONENTS Interpreter)
if(HARNESS_LLVM_READOBJ AND Python3_Interpreter_FOUND)
    add_test(NAME pe_readobj_crosscheck
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/analysis/compare_pe_readobj.py"
                     --inspector $<TARGET_FILE:executable-inspector>
                     --readobj "${HARNESS_LLVM_READOBJ}"
                     "${HARNESS_PE_FIXTURE_DIR}/fixexe.exe"
                     "${HARNESS_PE_FIXTURE_DIR}/fixlib.dll"
                     "${HARNESS_PE_FIXTURE_DIR}/fixaux.dll")
    # Corrupted images must be rejected without crashes or sanitizer reports (bounds check;
    # most informative in the ci-sanitize preset).
    add_test(NAME pe_inspector_mutation_fuzz
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_SOURCE_DIR}/tests/scripts/mutate_pe.py"
                     --inspector $<TARGET_FILE:executable-inspector> --count 500
                     --keep-dir "${CMAKE_BINARY_DIR}/fuzz-failures"
                     "${HARNESS_PE_FIXTURE_DIR}/fixexe.exe" "${HARNESS_PE_FIXTURE_DIR}/fixlib.dll")
else()
    message(WARNING "llvm-readobj or python3 not found: pe_readobj_crosscheck is not registered")
endif()

# Read-only sandbox and console drive mapping used to run the title (scripts/).
add_test(NAME scripts_ro_exec
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_ro_exec.sh" "${CMAKE_SOURCE_DIR}"
                 "${CMAKE_CURRENT_BINARY_DIR}/tmp/ro-exec")
set_tests_properties(scripts_ro_exec PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

# E3b smoke run with its K2 negative control (bench/memread).
add_test(NAME memread_smoke
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_memread_smoke.sh" $<TARGET_FILE:memread-bench>)
set_tests_properties(memread_smoke PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300 RESOURCE_LOCK gpu)

# T4: null descriptors read zero (ADR-0001), under the validation layer with controls.
# FitGirl GPU serialization: native GPU test executables under tests/gpu run through the shared
# exclusive GPU lock (CMAKE_TEST_LAUNCHER); script tests take the lock themselves.
function(fitgirl_gpu_subdirectory dir)
    set(_gpu_run "$ENV{FITGIRL_GPU_RUN}")
    if(NOT _gpu_run)
        set(_gpu_run "/home/raineri/fitgirl-work/bin/gpu-run")
    endif()
    if(EXISTS "${_gpu_run}")
        set(CMAKE_TEST_LAUNCHER "${_gpu_run};--label;ctest;--")
    endif()
    add_subdirectory(${dir})
endfunction()

fitgirl_gpu_subdirectory(gpu/null_descriptor)
fitgirl_gpu_subdirectory(gpu/rdna_exec)
fitgirl_gpu_subdirectory(gpu/rdna_gfx)
fitgirl_gpu_subdirectory(gpu/rect_list)

# Shader translation over a corpus of dumped title shaders (outside the repository; set
# HARNESS_SHADER_CORPUS_DIR to a directory of .bin files and HARNESS_SHADER_CORPUS_EXPECT to the
# expected summary line, e.g. "files=52 translated=51 failed=1 invalid=0").
set(HARNESS_SHADER_CORPUS_DIR "" CACHE PATH "Directory of dumped shader blobs for shader_corpus")
set(HARNESS_SHADER_CORPUS_EXPECT "" CACHE STRING "Expected shader-translate summary for the corpus")
if(HARNESS_HAVE_DXIL_SPIRV)
    fitgirl_gpu_subdirectory(gpu/xbox_shader_exec)
endif()
if(HARNESS_HAVE_DXIL_SPIRV AND HARNESS_SHADER_CORPUS_DIR AND HARNESS_SHADER_CORPUS_EXPECT)
    add_test(NAME shader_corpus
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_shader_corpus.sh"
                     $<TARGET_FILE:shader-translate> "${HARNESS_SHADER_CORPUS_DIR}"
                     "${HARNESS_SHADER_CORPUS_EXPECT}" "${CMAKE_CURRENT_BINARY_DIR}/tmp/shader-corpus")
    set_tests_properties(shader_corpus PROPERTIES TIMEOUT 600)
endif()

# This layer's texture sizes against the title's ttdb packs (outside the repository: set
# HARNESS_TTDB_DIR to the package root, which also holds the pack/*/data/ttdb story and DLC packs
# the title streams after the legal terms, 57 in all; data/ttdb alone has 46): no resource read may hit the title's
# compressed-chunk read-planning assertion (tools/ttdb-resource-sizes/main.cpp). CPU only.
# A contract test (label contract, docs/decisions/contract-tests.md): always registered, skipped
# (77) without the packs; HARNESS_TTDB_DIR in the environment overrides the configured directory.
set(HARNESS_TTDB_DIR "" CACHE PATH "The title's data/ttdb directory for ttdb_resource_sizes")
add_test(NAME ttdb_resource_sizes
         COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_ttdb_resource_sizes.sh"
                 $<TARGET_FILE:ttdb-resource-sizes> "${HARNESS_TTDB_DIR}")
set_tests_properties(ttdb_resource_sizes PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 300)

# Every test carries exactly one of the labels cpu/gpu (cmake/TestLabels.cmake), with a control:
# a listing with an unlabeled test must fail the check.
add_test(NAME test_labels
         COMMAND "${CMAKE_COMMAND}" -DCTEST=${CMAKE_CTEST_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR}
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_test_labels.cmake")
add_test(NAME test_labels_control_unlabeled
         COMMAND "${CMAKE_COMMAND}" -DJSON=${CMAKE_CURRENT_SOURCE_DIR}/fixtures/test-labels/unlabeled.json
                 -P "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_test_labels.cmake")
set_tests_properties(test_labels test_labels_control_unlabeled PROPERTIES TIMEOUT 60)
set_tests_properties(test_labels_control_unlabeled PROPERTIES
    PASS_REGULAR_EXPRESSION "test_labels: FAIL 3 of 5: unlabeled_probe=none both_probe=both locked_probe=gpu-resource-not-gpu\n")

# The boot milestone / stop signature parser (tools/boot-metric) on synthetic fixture runs.
if(Python3_Interpreter_FOUND)
    add_test(NAME boot_metric_parser
             COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_boot_metric.py"
                     "${CMAKE_SOURCE_DIR}/tools/boot-metric/fg-boot-metric"
                     "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/boot-metric")
    set_tests_properties(boot_metric_parser PROPERTIES TIMEOUT 60)
endif()

# RDNA2 decoder against llvm-mc on the title's code blobs (isa-code-*.bin dumped by a boot
# through D3D12XS_SHADER_DUMP; outside the repository). Needs llvm-mc-19.
set(HARNESS_RDNA_CORPUS_DIR "" CACHE PATH "Directory of dumped RDNA2 code blobs (isa-code-*.bin) for rdna_corpus")
if(HARNESS_RDNA_CORPUS_DIR)
    add_test(NAME rdna_corpus COMMAND harness_tests "--test-case=rdna decode: title corpus*")
    set_tests_properties(rdna_corpus PROPERTIES ENVIRONMENT "HARNESS_RDNA_CORPUS_DIR=${HARNESS_RDNA_CORPUS_DIR}"
                         TIMEOUT 900)
endif()

fitgirl_gpu_subdirectory(gpu/lifecycle)
