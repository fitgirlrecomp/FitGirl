# CTest labels for every test, from this one table (ADR-0001 section 3.4, docs/decisions/contract-tests.md).
#
#   cpu       runs without the GPU: `ctest -LE gpu` is safe without the GPU scheduler (bin/gpu-run)
#   gpu       needs the GPU: `ctest -L gpu` is exactly the set that must go through the scheduler
#   contract  a consumer-owned oracle on another owner's interface: producers run `ctest -L contract`
#
# Every test gets exactly one of cpu/gpu. Rules below add labels by test name (every matching rule
# applies); a test registered under tests/gpu/ (native GPU executables, CMAKE_TEST_LAUNCHER = gpu-run)
# or holding RESOURCE_LOCK gpu also gets gpu. A test with neither label (a new test nobody classified)
# or with both is reported at configure time and fails the check test test_labels.
#
# Adding a test: add or extend a rule here. Never default a test to cpu: an unclassified GPU test
# would then run outside the scheduler.
set(FITGIRL_TEST_LABEL_RULES
    # regex on the test name                                labels (comma separated)
    "^gpu_"                                                 gpu
    "^vulkan_"                                              gpu
    "^wine_vulkan_"                                         gpu
    "^vk_validation_"                                       gpu
    "^wine_d3d12_xs_"                                       gpu # each fixture creates a Vulkan device
    "^memread_smoke$"                                       gpu
    "^wine_(tls|stub|placeholder|xmem|xgameruntime|acphal|audio|gameinput|xcrdapi|xshader|xg)(_|$)" cpu
    "^(harness_tests|pe_runtime_layout|pe_readobj_crosscheck|pe_inspector_mutation_fuzz)$" cpu
    "^(scripts_ro_exec|sdk_graphics_abi|shader_corpus|rdna_corpus)$" cpu
    "^(test_labels|test_labels_control_unlabeled|boot_metric_parser)$" cpu
    "^ttdb_resource_sizes$"                                 cpu,contract # Nexus's oracle on rt::resource_bound_bytes and rt::resource_tiling (Vulkan+Nexus)
)

# Labels every test registered in `dir` and its subdirectories (call once, deferred, from the top).
function(fitgirl_label_tests dir)
    get_property(_tests DIRECTORY "${dir}" PROPERTY TESTS)
    string(FIND "${dir}/" "${CMAKE_SOURCE_DIR}/tests/gpu/" _under_gpu)
    foreach(_test IN LISTS _tests)
        # get_test_property leaves the variable as it was when the property is not set.
        set(_labels "")
        set(_locks "")
        get_test_property(${_test} DIRECTORY "${dir}" LABELS _labels)
        get_test_property(${_test} DIRECTORY "${dir}" RESOURCE_LOCK _locks)
        list(REMOVE_ITEM _labels NOTFOUND)
        set(_rules ${FITGIRL_TEST_LABEL_RULES})
        while(_rules)
            list(POP_FRONT _rules _regex _add)
            if(_test MATCHES "${_regex}")
                string(REPLACE "," ";" _add "${_add}")
                list(APPEND _labels ${_add})
            endif()
        endwhile()
        if(_under_gpu EQUAL 0 OR "gpu" IN_LIST _locks)
            list(APPEND _labels gpu)
        endif()
        list(REMOVE_DUPLICATES _labels)
        set(_classes 0)
        foreach(_class cpu gpu)
            if(_class IN_LIST _labels)
                math(EXPR _classes "${_classes} + 1")
            endif()
        endforeach()
        if(NOT _classes EQUAL 1)
            message(WARNING "test ${_test} (${dir}) needs exactly one of the labels cpu/gpu, has "
                            "'${_labels}': classify it in cmake/TestLabels.cmake (test_labels fails)")
        endif()
        if(_labels)
            set_tests_properties(${_test} DIRECTORY "${dir}" PROPERTIES LABELS "${_labels}")
        endif()
    endforeach()
    get_property(_subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(_sub IN LISTS _subdirs)
        fitgirl_label_tests("${_sub}")
    endforeach()
endfunction()
