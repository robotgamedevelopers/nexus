# Every test that reaches the window server of the machine it runs on is guarded (display_guard.h): no test shows a
# window, takes the keyboard focus or plays a sound on a person's screen (2026-12-04: the pull-request Macs are runners in
# the owner's login session on the Studio). A test file reaches it when it makes an AppKit application, window, focus,
# activation or sound, or starts the window program as a live window (`--windowed --demo`); each such file must refuse
# without NEXUS_TEST_DISPLAY=1 (refuseWithoutTestDisplay in C++ and Objective-C++, the variable itself elsewhere).
# Reads the source tree only: every test file under tests/, whatever tree it belongs to. Two workflows run it. ci.yml's
# linux and macos jobs run it as window_unit_display_guard_scan, with tests/behaviour and tests/fixtures/v1-parity
# removed first (.github/v1-alone.sh), on the pull requests ci.yml starts on. v2-unified.yml's Linux job runs it on
# every pull request over the whole tree, those two directories included.
#
#   cmake -DROOT=<source dir> [-DPLANT=<file> -DWORK=<dir>] -P display_guard_scan.cmake
#
# PLANT (the planted case, window_unit_display_guard_planted): <file> is copied under WORK with every line naming its
# guard removed, and the scan of WORK must name exactly that file unguarded, or it fails.

if(DEFINED PLANT)
    file(READ ${ROOT}/${PLANT} text)
    string(REGEX REPLACE "[^\n]*(refuseWithoutTestDisplay|NEXUS_TEST_DISPLAY|display_guard)[^\n]*\n" "" text "${text}")
    file(REMOVE_RECURSE ${WORK})
    file(WRITE ${WORK}/${PLANT} "${text}")
    set(ROOT ${WORK})
    set(EXPECT_UNGUARDED ${PLANT})
endif()
set(reach "sharedApplication|makeKeyAndOrderFront|orderFront|orderFrontRegardless|activateWithOptions|activateIgnoringOtherApps|NSSound|AudioQueueStart|AudioOutputUnitStart|NSBeep|\"--windowed\", \"--demo\"")
file(GLOB_RECURSE sources RELATIVE ${ROOT}
    ${ROOT}/tests/*.mm ${ROOT}/tests/*.m ${ROOT}/tests/*.cpp ${ROOT}/tests/*.c ${ROOT}/tests/*.py ${ROOT}/tests/*.cmake)
set(guarded "")
set(unguarded "")
foreach(source IN LISTS sources)
    if(source MATCHES "^tests/window/display_guard")
        continue()
    endif()
    file(READ ${ROOT}/${source} text)
    if(NOT text MATCHES "${reach}")
        continue()
    endif()
    if(text MATCHES "refuseWithoutTestDisplay|NEXUS_TEST_DISPLAY")
        list(APPEND guarded ${source})
    else()
        list(APPEND unguarded ${source})
    endif()
endforeach()
list(LENGTH guarded found)
if(DEFINED EXPECT_UNGUARDED)
    if(NOT unguarded STREQUAL EXPECT_UNGUARDED)
        message(FATAL_ERROR "display guard scan (planted): expected exactly ${EXPECT_UNGUARDED} unguarded, found "
            "'${unguarded}': the scan does not see a test that lost its guard")
    endif()
    message(STATUS "display guard scan (planted): ${EXPECT_UNGUARDED} found unguarded, as planted")
    return()
endif()
if(NOT unguarded STREQUAL "")
    string(REPLACE ";" ", " names "${unguarded}")
    message(FATAL_ERROR "display guard scan: these tests reach the window server (a window, the keyboard focus, an "
        "activation or a sound) with no refusal without NEXUS_TEST_DISPLAY=1: ${names}. Call "
        "nexus_test::refuseWithoutTestDisplay first (tests/window/display_guard.h)")
endif()
# Only the nightly's Mac jobs allow it: no pull-request workflow, action, CI script or deploy tool sets it.
file(GLOB_RECURSE setters RELATIVE ${ROOT} ${ROOT}/.github/* ${ROOT}/tools/*)
foreach(setter IN LISTS setters)
    if(setter STREQUAL ".github/workflows/nightly.yml" OR IS_DIRECTORY ${ROOT}/${setter})
        continue()
    endif()
    file(STRINGS ${ROOT}/${setter} lines REGEX "NEXUS_TEST_DISPLAY")
    if(lines)
        message(FATAL_ERROR "display guard scan: ${setter} names NEXUS_TEST_DISPLAY: only the nightly's Mac jobs "
            "(.github/workflows/nightly.yml) may let a test reach the window server")
    endif()
endforeach()
# The tests known to reach it today; fewer found means the scan has stopped seeing them.
if(found LESS 4)
    message(FATAL_ERROR "display guard scan: only ${found} guarded tests found (${guarded}); at least 4 are known")
endif()
message(STATUS "display guard scan: ${found} tests reach the window server, each guarded")
