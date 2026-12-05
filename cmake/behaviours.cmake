# The behaviours a person sees, each held by a test that runs on every pull request (tests/behaviours.txt,
# docs/ci-tiers.md "Behaviours"). A row is `<id> <test> <platform> [<twin>]`: <id> names the behaviour (lowercase
# letters, digits and dashes, once in the table), <test> the ctest that holds it, <platform> where that test is
# registered, as tests/tiers.txt's condition (ALWAYS, or CMake variables joined with +: APPLE, LINUX, WIN32,
# NEXUS_WINDOW, ...; here a variable may also be negated, !NEXUS_ANDROID, for a test another tier holds there), and <twin>, for a test that runs only in the nightly, the per-pull-request test that holds the
# same behaviour. <test> may name a sharded test by its base (window_input for window_input_shard_0 to _5): every shard
# then counts. Where the platform holds, the configure fails for a row whose test (or twin) this build does not
# register, whose test is tier_nightly with no twin, whose twin is not tier_pr, a malformed row and an id given twice.
# The line in the test that holds the behaviour carries `behaviour: <id>` in a comment, and .github/behaviours-check.sh
# fails a pull request that removes a row or changes a marked line without the owner's words for that id.
#
# The top-level CMakeLists.txt includes this after cmake/tiers.cmake: its deferred call runs after the tiers are given.

if(NOT DEFINED NEXUS_BEHAVIOURS_TABLE)
    set(NEXUS_BEHAVIOURS_TABLE "${CMAKE_CURRENT_LIST_DIR}/../tests/behaviours.txt")
endif()

# The tests of <name> in this build, into <out>: the test itself, else its shards (<name>_shard_<n>). Each entry is
# <dir>|<test>.
function(nexus_behaviour_tests entries name out)
    set(found "")
    foreach(entry IN LISTS entries)
        string(REGEX MATCH "[^|]*$" test "${entry}")
        if(test STREQUAL name)
            set(${out} "${entry}" PARENT_SCOPE)
            return()
        endif()
        if(test MATCHES "^${name}_shard_[0-9]+$")
            list(APPEND found "${entry}")
        endif()
    endforeach()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

# TRUE into <out> when every test of <found> carries tier_pr.
function(nexus_behaviour_pr found out)
    set(all TRUE)
    foreach(entry IN LISTS found)
        string(REGEX MATCH "^[^|]*" dir "${entry}")
        string(REGEX MATCH "[^|]*$" test "${entry}")
        get_property(labels TEST "${test}" DIRECTORY "${dir}" PROPERTY LABELS)
        if(NOT "tier_pr" IN_LIST labels)
            set(all FALSE)
        endif()
    endforeach()
    set(${out} ${all} PARENT_SCOPE)
endfunction()

function(nexus_test_behaviours)
    nexus_tiers_collect("${PROJECT_SOURCE_DIR}" entries)
    file(STRINGS "${NEXUS_BEHAVIOURS_TABLE}" rows)
    set(ids "")
    set(checked 0)
    foreach(row IN LISTS rows)
        string(REGEX REPLACE "#.*$" "" row "${row}")
        string(STRIP "${row}" row)
        if(row STREQUAL "")
            continue()
        endif()
        string(REGEX REPLACE "[ \t]+" ";" fields "${row}")
        list(LENGTH fields count)
        if(count LESS 3 OR count GREATER 4)
            message(FATAL_ERROR "tests/behaviours.txt: expected `<id> <test> <platform> [<twin>]`, got: ${row}")
        endif()
        list(GET fields 0 id)
        list(GET fields 1 name)
        list(GET fields 2 condition)
        set(twin "")
        if(count EQUAL 4)
            list(GET fields 3 twin)
        endif()
        if(NOT id MATCHES "^[a-z0-9]+(-[a-z0-9]+)*$")
            message(FATAL_ERROR "tests/behaviours.txt: the id ${id} is not lowercase letters, digits and dashes")
        endif()
        if(id IN_LIST ids)
            message(FATAL_ERROR "tests/behaviours.txt: the id ${id} has a second row")
        endif()
        list(APPEND ids "${id}")
        set(holds TRUE)
        if(NOT condition STREQUAL "ALWAYS")
            string(REPLACE "+" ";" variables "${condition}")
            foreach(variable IN LISTS variables)
                if(variable MATCHES "^!(.+)$")
                    if(${CMAKE_MATCH_1})
                        set(holds FALSE)
                    endif()
                elseif(NOT ${variable})
                    set(holds FALSE)
                endif()
            endforeach()
        endif()
        if(NOT holds)
            continue()
        endif()
        nexus_behaviour_tests("${entries}" "${name}" found)
        if(NOT found)
            message(FATAL_ERROR "tests/behaviours.txt: ${id}'s test ${name} (where ${condition}) is not a test of "
                "this build: the behaviour would have nothing holding it. Name the test that holds it now, or, if the "
                "owner ruled the behaviour away, remove the row with his words in the pull request (AGENTS.md).")
        endif()
        nexus_behaviour_pr("${found}" pr)
        if(twin STREQUAL "")
            if(NOT pr)
                message(FATAL_ERROR "tests/behaviours.txt: ${id}'s test ${name} runs only in the nightly "
                    "(tests/tiers.txt): a behaviour is held on every pull request. Move the test to the pr tier, or "
                    "name a per-pull-request twin that holds the same behaviour as the row's fourth field.")
            endif()
        else()
            nexus_behaviour_tests("${entries}" "${twin}" twins)
            if(NOT twins)
                message(FATAL_ERROR "tests/behaviours.txt: ${id}'s twin ${twin} (where ${condition}) is not a test of this build")
            endif()
            nexus_behaviour_pr("${twins}" twin_pr)
            if(NOT twin_pr)
                message(FATAL_ERROR "tests/behaviours.txt: ${id}'s twin ${twin} runs only in the nightly: a twin is "
                    "the per-pull-request test that holds the behaviour")
            endif()
        endif()
        math(EXPR checked "${checked} + 1")
    endforeach()
    list(LENGTH ids total)
    message(STATUS "Behaviours: ${checked} of ${total} held by a per-pull-request test in this build (tests/behaviours.txt)")
endfunction()

cmake_language(DEFER DIRECTORY "${PROJECT_SOURCE_DIR}" CALL nexus_test_behaviours)
