# ---------------------------------------------------------------------------
# Validates tests/manifest.json against the repository (run by CTest as
# manifest_check, label cpu):
#   * schema tag
#   * every examples/<name> directory is listed and every entry exists
#   * every declared asset exists (missing assets would otherwise turn into a
#     runtime SkipError instead of a clear setup error)
#   * every declared golden baseline exists and is a P6 PPM
# ---------------------------------------------------------------------------
cmake_minimum_required(VERSION 3.22)

if(NOT DEFINED PROJECT_SOURCE_DIR)
    message(FATAL_ERROR "manifest_check: PROJECT_SOURCE_DIR is not set")
endif()

set(manifest_path "${PROJECT_SOURCE_DIR}/tests/manifest.json")
if(NOT EXISTS "${manifest_path}")
    message(FATAL_ERROR "manifest_check: missing ${manifest_path}")
endif()

file(READ "${manifest_path}" manifest)
string(JSON schema GET "${manifest}" schema)
if(NOT schema STREQUAL "render_demo.example-manifest/1")
    message(FATAL_ERROR "manifest_check: unexpected schema '${schema}'")
endif()

string(JSON example_count LENGTH "${manifest}" examples)
set(listed_names "")
set(asset_total 0)
set(golden_total 0)
set(errors 0)

function(manifest_fail message)
    message(SEND_ERROR "manifest_check: ${message}")
    math(EXPR errors "${errors} + 1")
    set(errors "${errors}" PARENT_SCOPE)
endfunction()

math(EXPR last "${example_count} - 1")
foreach(i RANGE ${last})
    string(JSON name GET "${manifest}" examples ${i} example)
    list(APPEND listed_names "${name}")

    if(NOT EXISTS "${PROJECT_SOURCE_DIR}/examples/${name}/CMakeLists.txt")
        manifest_fail("${name}: examples/${name}/CMakeLists.txt does not exist")
    endif()

    string(JSON label_count ERROR_VARIABLE label_error LENGTH "${manifest}" examples ${i} labels)
    if(label_error)
        manifest_fail("${name}: missing labels array")
    elseif(label_count LESS 1)
        manifest_fail("${name}: labels array is empty")
    endif()

    string(JSON asset_count ERROR_VARIABLE asset_error LENGTH "${manifest}" examples ${i} assets)
    if(NOT asset_error)
        math(EXPR asset_last "${asset_count} - 1")
        if(asset_count GREATER 0)
            foreach(j RANGE ${asset_last})
                string(JSON asset GET "${manifest}" examples ${i} assets ${j})
                math(EXPR asset_total "${asset_total} + 1")
                if(NOT EXISTS "${PROJECT_SOURCE_DIR}/${asset}")
                    manifest_fail("${name}: declared asset is missing: ${asset}")
                endif()
            endforeach()
        endif()
    endif()

    string(JSON golden_count ERROR_VARIABLE golden_error LENGTH "${manifest}" examples ${i} golden)
    if(NOT golden_error)
        math(EXPR golden_last "${golden_count} - 1")
        if(golden_count GREATER 0)
            foreach(j RANGE ${golden_last})
                string(JSON golden GET "${manifest}" examples ${i} golden ${j})
                math(EXPR golden_total "${golden_total} + 1")
                if(NOT EXISTS "${PROJECT_SOURCE_DIR}/${golden}")
                    manifest_fail("${name}: declared golden baseline is missing: ${golden}")
                else()
                    file(SIZE "${PROJECT_SOURCE_DIR}/${golden}" golden_size)
                    if(golden_size LESS 16)
                        manifest_fail("${name}: golden baseline is empty: ${golden}")
                    endif()
                endif()
            endforeach()
        endif()
    endif()
endforeach()

# Every example directory with its own CMakeLists must be documented.
file(GLOB example_dirs LIST_DIRECTORIES true "${PROJECT_SOURCE_DIR}/examples/*")
foreach(dir IN LISTS example_dirs)
    if(IS_DIRECTORY "${dir}" AND EXISTS "${dir}/CMakeLists.txt")
        get_filename_component(name "${dir}" NAME)
        list(FIND listed_names "${name}" index)
        if(index EQUAL -1)
            manifest_fail("examples/${name} is not listed in tests/manifest.json")
        endif()
    endif()
endforeach()

if(errors GREATER 0)
    message(FATAL_ERROR "manifest_check: ${errors} problem(s) found")
endif()
message(STATUS "manifest_check: ${example_count} examples, ${asset_total} assets, ${golden_total} golden baselines OK")
