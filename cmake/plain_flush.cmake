# NEXUS_TEST_PLAIN_FLUSH: on a Mac, tests that write a store or a vault many times, and are about something else, run with
# F_FULLFSYNC made a plain fsync. The drive empties its cache for one asker at a time: about 4 ms alone, three to four times
# that with eight or more at once, and these tests ask 500 to 4500 times each. Eight of them together took 25 to 58 s of
# their 60 on the Mac that runs CI, and 0.5 to 9 s with this on.
#
# Nothing nexus ships knows of it. The programs under test are the ones every build makes, with their full flush; a small
# library that only this file builds is put into the named tests' own processes by dyld. It is off by default, and
# v2-unified.yml's macos-arm64 leg turns it on. A test about the flush itself, a crash or a file's durability is never named
# here (core_*, app_store*, app_vault*, app_signin_*, app_migration_importer_*).
option(NEXUS_TEST_PLAIN_FLUSH "macOS: the tests named in cmake/plain_flush.cmake flush with a plain fsync (CI's Mac leg)" OFF)
if(NEXUS_TEST_PLAIN_FLUSH)
    if(NOT APPLE)
        message(FATAL_ERROR "NEXUS_TEST_PLAIN_FLUSH is for macOS: elsewhere a flush is already a plain fsync")
    endif()
    add_library(nexus_test_plain_flush SHARED "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/plain_flush.cpp")
    target_compile_options(nexus_test_plain_flush PRIVATE -Wall -Wextra -Wpedantic -Werror)
    # The check that it is there and does what it says, and that a program without it still has the full flush.
    add_executable(nexus_test_plain_flush_check "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/plain_flush_check.cpp")
    target_compile_options(nexus_test_plain_flush_check PRIVATE -Wall -Wextra -Wpedantic -Werror)
    add_dependencies(nexus_test_plain_flush_check nexus_test_plain_flush)
    add_test(NAME macos_plain_flush_in COMMAND nexus_test_plain_flush_check in)
    add_test(NAME macos_plain_flush_out COMMAND nexus_test_plain_flush_check out)
    set_tests_properties(macos_plain_flush_in macos_plain_flush_out PROPERTIES LABELS check TIMEOUT 20)

    function(nexus_plain_flush dir)
        foreach(test IN LISTS ARGN)
            get_property(there TEST ${test} DIRECTORY "${dir}" PROPERTY TIMEOUT SET)
            if(NOT there)
                message(FATAL_ERROR "cmake/plain_flush.cmake names ${test}, which ${dir} has not (with a TIMEOUT)")
            endif()
            set_property(TEST ${test} DIRECTORY "${dir}" APPEND PROPERTY
                ENVIRONMENT "DYLD_INSERT_LIBRARIES=$<TARGET_FILE:nexus_test_plain_flush>")
        endforeach()
    endfunction()
    nexus_plain_flush("${CMAKE_CURRENT_SOURCE_DIR}" macos_plain_flush_in)
    nexus_plain_flush("${CMAKE_CURRENT_SOURCE_DIR}/app"
        app_engine_own_link_test app_engine_own_link_work_test app_engine_own_link_ends_test
        app_engine_wall_test app_engine_window_sync_l3a_test
        app_engine_restart_stop_test_admin app_engine_restart_stop_test_cut
        app_engine_restart_stop_test_muse app_engine_restart_stop_test_stopped
        app_engine_claude_renewal_engine_test app_engine_account_settle_test app_engine_account_homes_test
        app_engine_seat_endpoint_test_drivers app_engine_seat_endpoint_test_calls
        app_engine_roster_aside_test app_engine_sign_in_test app_engine_bridge_test
        app_engine_application_pair_test app_engine_git_grant_functional_test app_engine_claude_token_test)
    nexus_plain_flush("${CMAKE_CURRENT_SOURCE_DIR}/app/migration/tests" v1_to_v2_handover_rehearsal_test)
endif()
