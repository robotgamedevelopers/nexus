# Each test's tier, as one more label (docs/ci-tiers.md): tier_pr, run by every pull request, or tier_nightly, run by
# the nightly; every test gets exactly one. A unit test is tier_pr and any other test tier_nightly, unless
# tests/tiers.txt moves it: a row there is `<test> <pr|nightly> <condition>`, where <condition> is the CMake variables
# (joined with +) that are all true wherever the test is registered, or ALWAYS. A row whose condition holds but whose
# test this build does not register fails the configure, and so does a malformed row, a second row for one test, or a
# test that already carries a tier label: a test the table names cannot quietly drop out of its tier.
#
# The top-level CMakeLists.txt includes this after its last test; nexus_test_tiers() runs at the end of its configure.
#
# tier_pr_build: the targets the tier_pr tests run and nothing else, from what cmake/test_targets.cmake recorded of each
# test's command line (and its NEXUS_NEEDS property). The per-pull-request build jobs build it in place of all, so a
# change that relinks every program (the policy runtime's archive, say) relinks only those. A tier_pr test whose
# program would not be built by it fails the configure here; a program it starts by a path of its own and does not
# declare fails the test itself, never skips it (.github/ctest.sh).
#
# tier_pr_build_window: the same for the tier_pr tests registered under tests/window, the window's, but for those that
# run the nexus program (the screenshots from a state), and nothing else: ci.yml's linux-window job builds it, since the
# linux job already builds and runs the rest. tier_pr_build_window_program: the same for the window's tier_pr tests
# that run the nexus program, which links the whole server; ci.yml's linux-window-program job builds it, beside
# linux-window. One job that built both rebuilt the server and the window for a change to a header they share, past
# its 2 minutes (#832); in two jobs each builds half of that, at once.
#
# test-targets.txt in the build directory: every test of this build, one line each, `<test> <target>...` (the
# buildable targets it runs, found the same way; none after the name when it runs no program of this build). A CI job
# that runs a selection of tests other than a tier (a model shard) builds what its tests run from it
# (.github/build-tests.sh), never from a list of its own. target-files.txt beside it: each of those targets with the
# file it makes (`<target> <path>`, or `-` for a target that makes no one file), so a job can hand the programs it built to
# the jobs that run them (.github/workflows/models.yml).

# The table; the planted cases (.github/tiers-selftest.sh) give their own.
if(NOT DEFINED NEXUS_TIERS_TABLE)
    set(NEXUS_TIERS_TABLE "${CMAKE_CURRENT_LIST_DIR}/../tests/tiers.txt")
endif()

# Every test registered in <dir> and below, as <dir>|<name>.
function(nexus_tiers_collect dir out)
    get_property(tests DIRECTORY "${dir}" PROPERTY TESTS)
    set(found "")
    foreach(test IN LISTS tests)
        list(APPEND found "${dir}|${test}")
    endforeach()
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(sub IN LISTS subdirs)
        nexus_tiers_collect("${sub}" more)
        list(APPEND found ${more})
    endforeach()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

# The buildable targets the test <name> (registered in <dir>) runs, into <out>; fails the configure for one that
# cmake/test_targets.cmake did not record, whose command is a file in the build tree that no target builds, or that
# needs a name that is not a target.
function(nexus_test_needs dir name out)
    get_property(recorded GLOBAL PROPERTY "NEXUS_TEST_RECORDED_${name}")
    if(NOT recorded)
        message(FATAL_ERROR "${name} is a test registered before cmake/test_targets.cmake was included: "
            "nothing can know what it runs")
    endif()
    get_property(command GLOBAL PROPERTY "NEXUS_TEST_COMMAND_${name}")
    get_property(needs GLOBAL PROPERTY "NEXUS_TEST_NEEDS_${name}")
    get_property(declared TEST "${name}" DIRECTORY "${dir}" PROPERTY NEXUS_NEEDS)
    list(APPEND needs ${declared})
    if(TARGET "${command}")
        list(APPEND needs "${command}")
    elseif(NOT command MATCHES "\\$<" AND IS_ABSOLUTE "${command}")
        cmake_path(IS_PREFIX CMAKE_BINARY_DIR "${command}" NORMALIZE in_build)
        if(in_build)
            message(FATAL_ERROR "${name} is a test whose command, ${command}, is in the build tree but no "
                "target's: nothing would build it for its tier or shard. Name the target (or $<TARGET_FILE:...>) instead.")
        endif()
    endif()
    set(buildable "")
    foreach(target IN LISTS needs)
        if(NOT TARGET "${target}")
            message(FATAL_ERROR "${name} is a test that needs ${target}, which is not a target of this build")
        endif()
        get_target_property(aliased "${target}" ALIASED_TARGET)
        if(aliased)
            set(target "${aliased}")
        endif()
        get_target_property(imported "${target}" IMPORTED)
        if(NOT imported)
            list(APPEND buildable "${target}")
        endif()
    endforeach()
    set(${out} "${buildable}" PARENT_SCOPE)
endfunction()

function(nexus_test_tiers)
    nexus_tiers_collect("${PROJECT_SOURCE_DIR}" entries)
    set(names "")
    foreach(entry IN LISTS entries)
        string(REGEX MATCH "[^|]*$" name "${entry}")
        list(APPEND names "${name}")
    endforeach()

    file(STRINGS "${NEXUS_TIERS_TABLE}" rows)
    set(moved "")
    foreach(row IN LISTS rows)
        string(REGEX REPLACE "#.*$" "" row "${row}")
        string(STRIP "${row}" row)
        if(row STREQUAL "")
            continue()
        endif()
        string(REGEX REPLACE "[ \t]+" ";" fields "${row}")
        list(LENGTH fields count)
        if(NOT count EQUAL 3)
            message(FATAL_ERROR "tests/tiers.txt: expected `<test> <pr|nightly> <condition>`, got: ${row}")
        endif()
        list(GET fields 0 name)
        list(GET fields 1 tier)
        list(GET fields 2 condition)
        if(NOT tier MATCHES "^(pr|nightly)$")
            message(FATAL_ERROR "tests/tiers.txt: ${name}'s tier is ${tier}, not pr or nightly")
        endif()
        if(name IN_LIST moved)
            message(FATAL_ERROR "tests/tiers.txt: ${name} has a second row")
        endif()
        set(holds TRUE)
        if(NOT condition STREQUAL "ALWAYS")
            string(REPLACE "+" ";" variables "${condition}")
            foreach(variable IN LISTS variables)
                if(NOT ${variable})
                    set(holds FALSE)
                endif()
            endforeach()
        endif()
        if(NOT holds)
            continue()
        endif()
        if(NOT name IN_LIST names)
            message(FATAL_ERROR "tests/tiers.txt: ${name} (${tier}, where ${condition}) is not a test of this build")
        endif()
        list(APPEND moved "${name}")
        set(tier_of_${name} "${tier}")
    endforeach()

    set(pr 0)
    set(nightly 0)
    set(pr_targets "")
    set(window_pr_targets "")
    set(window_program_targets "")
    set(test_targets "")
    set(all_targets "")
    foreach(entry IN LISTS entries)
        string(REGEX MATCH "^[^|]*" dir "${entry}")
        string(REGEX MATCH "[^|]*$" name "${entry}")
        get_property(labels TEST "${name}" DIRECTORY "${dir}" PROPERTY LABELS)
        if("tier_pr" IN_LIST labels OR "tier_nightly" IN_LIST labels)
            message(FATAL_ERROR "${name} already has a tier label: tiers come from tests/tiers.txt alone")
        endif()
        if(DEFINED tier_of_${name})
            set(tier "${tier_of_${name}}")
        elseif("unit" IN_LIST labels)
            set(tier pr)
        else()
            set(tier nightly)
        endif()
        set_property(TEST "${name}" DIRECTORY "${dir}" APPEND PROPERTY LABELS "tier_${tier}")
        math(EXPR ${tier} "${${tier}} + 1")
        nexus_test_needs("${dir}" "${name}" needs)
        list(REMOVE_DUPLICATES needs)
        list(JOIN needs " " needs_line)
        string(STRIP "${name} ${needs_line}" needs_line)
        string(APPEND test_targets "${needs_line}\n")
        if(tier STREQUAL "pr")
            list(APPEND pr_targets ${needs})
            set(_window_dir "${PROJECT_SOURCE_DIR}/tests/window")
            cmake_path(IS_PREFIX _window_dir "${dir}" NORMALIZE _in_window_dir)
            if(_in_window_dir)
                if("nexus" IN_LIST needs)
                    list(APPEND window_program_targets ${needs})
                else()
                    list(APPEND window_pr_targets ${needs})
                endif()
            endif()
        endif()
        list(APPEND all_targets ${needs})
    endforeach()
    file(WRITE "${CMAKE_BINARY_DIR}/test-targets.txt" "${test_targets}")
    list(REMOVE_DUPLICATES all_targets)
    set(target_files "")
    foreach(target IN LISTS all_targets)
        get_target_property(type "${target}" TYPE)
        if(type MATCHES "^(EXECUTABLE|SHARED_LIBRARY|MODULE_LIBRARY|STATIC_LIBRARY)$")
            string(APPEND target_files "${target} $<TARGET_FILE:${target}>\n")
        else()
            string(APPEND target_files "${target} -\n")
        endif()
    endforeach()
    # A multi-config generator (Visual Studio on Windows) evaluates $<TARGET_FILE> once per configuration, so each
    # configuration gets its own file there (target-files-Release.txt, ...); one file would be written with different
    # contents and the generate step fails. Single-config builds (Ninja, Make: CI's) keep target-files.txt.
    get_property(nexus_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(nexus_multi_config)
        file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/target-files-$<CONFIG>.txt" CONTENT "${target_files}")
    else()
        file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/target-files.txt" CONTENT "${target_files}")
    endif()
    list(REMOVE_DUPLICATES pr_targets)
    add_custom_target(tier_pr_build)
    if(pr_targets)
        add_dependencies(tier_pr_build ${pr_targets})
    endif()
    # The same for the tier_pr tests registered under tests/window alone: those that run the nexus program
    # (ci.yml's linux-window-program job) and the rest (its linux-window job).
    list(REMOVE_DUPLICATES window_pr_targets)
    add_custom_target(tier_pr_build_window)
    if(window_pr_targets)
        add_dependencies(tier_pr_build_window ${window_pr_targets})
    endif()
    list(REMOVE_DUPLICATES window_program_targets)
    add_custom_target(tier_pr_build_window_program)
    if(window_program_targets)
        add_dependencies(tier_pr_build_window_program ${window_program_targets})
    endif()
    list(LENGTH pr_targets built)
    message(STATUS "Test tiers: tier_pr_build builds ${built} targets for the tier_pr tests")
    message(STATUS "Test tiers: ${pr} on every pull request (tier_pr), ${nightly} in the nightly (tier_nightly)")
endfunction()

cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL nexus_test_tiers)
