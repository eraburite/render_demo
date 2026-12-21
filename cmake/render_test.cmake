# ---------------------------------------------------------------------------
# CTest integration for the render examples (test framework design doc 4.7).
#
# add_render_test(<target> [FRAMES N] [TIMEOUT S] [TEST_NAME name]
#                 [ARGS ...] [LABELS ...])
#
# Registers <target>_smoke which runs the example headlessly for a few frames
# with zero assertions tolerated for validation errors.  Exit code 77 means
# "skipped" (missing capability / asset) and is NOT a failure.
# ---------------------------------------------------------------------------
function(add_render_test target)
    cmake_parse_arguments(RT "" "FRAMES;TIMEOUT;TEST_NAME" "ARGS;LABELS" ${ARGN})
    if(NOT RT_FRAMES)
        set(RT_FRAMES 3)
    endif()
    if(NOT RT_TIMEOUT)
        set(RT_TIMEOUT 120)
    endif()
    if(NOT RT_TEST_NAME)
        set(RT_TEST_NAME "${target}_smoke")
    endif()
    set(RT_ALL_LABELS "smoke")
    if(RT_LABELS)
        list(APPEND RT_ALL_LABELS ${RT_LABELS})
    endif()
    if(BUILD_TESTING)
        add_test(NAME ${RT_TEST_NAME}
                 COMMAND $<TARGET_FILE:${target}> --frames ${RT_FRAMES} --verify --strict-validation ${RT_ARGS}
                 WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
        set_tests_properties(${RT_TEST_NAME} PROPERTIES
            LABELS "${RT_ALL_LABELS}"
            TIMEOUT ${RT_TIMEOUT}
            SKIP_RETURN_CODE 77
            RESOURCE_LOCK gpu)
    endif()
endfunction()

# add_render_golden_test(<target> [ARGS ...]) registers a golden comparison
# run; the example must implement --golden/--update-golden itself.  The label
# golden is kept separate so CI can opt in to vendor-specific baselines.
function(add_render_golden_test target)
    cmake_parse_arguments(RT "" "FRAMES;TIMEOUT;TEST_NAME;GOLDEN_DIR" "ARGS;LABELS" ${ARGN})
    if(NOT RT_FRAMES)
        set(RT_FRAMES 3)
    endif()
    if(NOT RT_TIMEOUT)
        set(RT_TIMEOUT 180)
    endif()
    if(NOT RT_TEST_NAME)
        set(RT_TEST_NAME "${target}_golden")
    endif()
    if(NOT RT_GOLDEN_DIR)
        set(RT_GOLDEN_DIR "${PROJECT_SOURCE_DIR}/tests/golden")
    endif()
    set(RT_ALL_LABELS "golden")
    if(RT_LABELS)
        list(APPEND RT_ALL_LABELS ${RT_LABELS})
    endif()
    if(BUILD_TESTING)
        add_test(NAME ${RT_TEST_NAME}
                 COMMAND $<TARGET_FILE:${target}> --frames ${RT_FRAMES} --golden ${RT_GOLDEN_DIR} --strict-validation ${RT_ARGS}
                 WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
        set_tests_properties(${RT_TEST_NAME} PROPERTIES
            LABELS "${RT_ALL_LABELS}"
            TIMEOUT ${RT_TIMEOUT}
            SKIP_RETURN_CODE 77
            RESOURCE_LOCK gpu)
    endif()
endfunction()
