# A nightly has no time limit (Glenn, 2026-11-21 and 2026-11-30). With NEXUS_TLC_UNCAPPED=ON, the nightly's configure,
# no test of any kind has one: each test's own TIMEOUT (the 2-minute caps of the per-pull-request unit and functional
# tests, whose definitions keep them) becomes 0, which ctest reads as none, and so does a test that names none, which
# would otherwise get ctest's default of 1500 s. Without the option every test keeps its cap. Include it last, once
# every test is registered. .github/test-timeouts-selftest.sh plants both configures (tests/ci/test-timeouts), and
# .github/nightly-no-limit-check.sh holds the nightly to the option and CMakeLists.txt to this include.

# Every test registered in <dir> and below, as <dir>|<name>.
function(nexus_timeouts_collect dir out)
    get_property(tests DIRECTORY "${dir}" PROPERTY TESTS)
    set(found "")
    foreach(test IN LISTS tests)
        list(APPEND found "${dir}|${test}")
    endforeach()
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(sub IN LISTS subdirs)
        nexus_timeouts_collect("${sub}" more)
        list(APPEND found ${more})
    endforeach()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

if(NEXUS_TLC_UNCAPPED)
    nexus_timeouts_collect("${CMAKE_CURRENT_SOURCE_DIR}" nexus_every_test)
    foreach(entry IN LISTS nexus_every_test)
        string(REPLACE "|" ";" entry "${entry}")
        list(GET entry 0 dir)
        list(GET entry 1 name)
        set_property(TEST "${name}" DIRECTORY "${dir}" PROPERTY TIMEOUT 0)
    endforeach()
endif()
