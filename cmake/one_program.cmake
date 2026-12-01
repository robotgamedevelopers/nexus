# One program (docs/builds.md "One program"; Glenn, 2026-11-30: "The whole point is Nexus is single executable"):
# every executable target this configure made, written to programs.txt as `<target> <its first source>`, the source
# relative to the repository. tests/build/one_program_check.cmake (build_unit_one_program) reads the record: a program
# whose sources are a test's (under a tests/ folder) is a test, and any other must be on that file's list, which only
# shrinks (docs/roadmap.sexp t-one-app). Included at the end of the top CMakeLists.txt, once every target is made.
function(nexus_program_targets dir out)
    get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(sub IN LISTS subdirs)
        # nexus's own folders only: not Prax's, which FetchContent puts under the build tree.
        cmake_path(IS_PREFIX PROJECT_SOURCE_DIR "${sub}" NORMALIZE inside)
        cmake_path(IS_PREFIX CMAKE_BINARY_DIR "${sub}" NORMALIZE built)
        if(inside AND NOT built)
            nexus_program_targets("${sub}" more)
            list(APPEND targets ${more})
        endif()
    endforeach()
    set(${out} "${targets}" PARENT_SCOPE)
endfunction()
nexus_program_targets("${PROJECT_SOURCE_DIR}" nexus_all_targets)
set(nexus_programs_record "")
foreach(target IN LISTS nexus_all_targets)
    get_target_property(type ${target} TYPE)
    if(NOT type STREQUAL "EXECUTABLE")
        continue()
    endif()
    get_target_property(dir ${target} SOURCE_DIR)
    get_target_property(sources ${target} SOURCES)
    set(first "")
    foreach(source IN LISTS sources)
        if(NOT source MATCHES "^\\$<")
            set(first "${source}")
            break()
        endif()
    endforeach()
    cmake_path(ABSOLUTE_PATH first BASE_DIRECTORY "${dir}" NORMALIZE)
    cmake_path(RELATIVE_PATH first BASE_DIRECTORY "${PROJECT_SOURCE_DIR}")
    string(APPEND nexus_programs_record "${target} ${first}\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/programs.txt" "${nexus_programs_record}")
add_test(NAME build_unit_one_program COMMAND ${CMAKE_COMMAND} "-DRECORD=${CMAKE_BINARY_DIR}/programs.txt"
    -P "${PROJECT_SOURCE_DIR}/tests/build/one_program_check.cmake")
set_tests_properties(build_unit_one_program PROPERTIES LABELS unit TIMEOUT 30)
# The check sees a program that is not on the list: the one PR #469 added, a program of its own for `nexus ui`.
add_test(NAME build_unit_one_program_detects COMMAND ${CMAKE_COMMAND}
    "-DRECORD=${PROJECT_SOURCE_DIR}/tests/build/one_program_planted.txt"
    -P "${PROJECT_SOURCE_DIR}/tests/build/one_program_check.cmake")
set_tests_properties(build_unit_one_program_detects PROPERTIES LABELS unit TIMEOUT 30
    PASS_REGULAR_EXPRESSION "one_program:FAIL nexus-ui")
# bin/ as the build made it: every nexus-* there is the program, a link to it, or on the shrinking list of
# tests/build/one_program_bin_check.cmake, so a helper built by a custom command (go build, cargo), which is no
# executable target, is held to one program too. The build tree is the helpers' bin/ (beside nexus; on macOS bin is a
# link to the tree). Only where the link builds the program and its helpers.
if(TARGET nexus AND NEXUS_LINK)
    add_test(NAME build_unit_one_program_bin COMMAND ${CMAKE_COMMAND} "-DBIN=${CMAKE_BINARY_DIR}"
        -P "${PROJECT_SOURCE_DIR}/tests/build/one_program_bin_check.cmake")
    set_tests_properties(build_unit_one_program_bin PROPERTIES LABELS unit TIMEOUT 30)
endif()
add_test(NAME build_unit_one_program_bin_detects COMMAND ${CMAKE_COMMAND}
    "-DWORK=${CMAKE_BINARY_DIR}/one_program_bin_planted"
    "-DCHECK=${PROJECT_SOURCE_DIR}/tests/build/one_program_bin_check.cmake"
    -P "${PROJECT_SOURCE_DIR}/tests/build/one_program_bin_planted.cmake")
set_tests_properties(build_unit_one_program_bin_detects PROPERTIES LABELS unit TIMEOUT 30
    PASS_REGULAR_EXPRESSION "one_program_bin:FAIL nexus-sprint:")
