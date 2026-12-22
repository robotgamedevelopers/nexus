if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(app_drivers_test_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_drivers_test_warnings /W4 /WX /permissive- /utf-8 /w44061 /w44062)
    endif()
else()
    set(app_drivers_test_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()

add_executable(app_drivers_walk drivers_walk.cpp)
target_link_libraries(app_drivers_walk PRIVATE nexus_app_drivers_mock_on)
target_compile_options(app_drivers_walk PRIVATE ${app_drivers_test_warnings})

# The Grok child batch's trace walk (models/GrokChildBatchTrace.tla).
add_executable(app_drivers_grok_batch_walk grok_batch_walk.cpp)
target_link_libraries(app_drivers_grok_batch_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_grok_batch_walk PRIVATE ${app_drivers_test_warnings})

# Keeping each vendor CLI up to date: the trace walk (models/VendorUpdateTrace.tla).
add_executable(app_drivers_vendor_update_walk vendor_update_walk.cpp)
target_link_libraries(app_drivers_vendor_update_walk PRIVATE nexus_app_drivers_base)
target_compile_options(app_drivers_vendor_update_walk PRIVATE ${app_drivers_test_warnings})
# The server's half of it (vendor_update_service.h): the trace walk (models/VendorUpdateServiceTrace.tla).
add_executable(app_drivers_vendor_update_service_walk vendor_update_service_walk.cpp)
target_link_libraries(app_drivers_vendor_update_service_walk PRIVATE nexus_app_drivers_base)
target_compile_options(app_drivers_vendor_update_service_walk PRIVATE ${app_drivers_test_warnings})

if(APP_DRIVERS_TESTS)
    add_executable(muse_terminal_test muse_terminal_test.cpp)
    target_link_libraries(muse_terminal_test PRIVATE nexus_app_drivers)
    target_compile_options(muse_terminal_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME muse_terminal_unit COMMAND muse_terminal_test)
    set_tests_properties(muse_terminal_unit PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(fake_vendor_cli fake_vendor_cli.cpp)
    target_link_libraries(fake_vendor_cli PRIVATE nexus_app_drivers)
    target_compile_options(fake_vendor_cli PRIVATE ${app_drivers_test_warnings})

    add_executable(app_drivers_test drivers_test.cpp)
    target_link_libraries(app_drivers_test PRIVATE nexus_app_drivers_mock_on)
    target_compile_options(app_drivers_test PRIVATE ${app_drivers_test_warnings})
    target_compile_definitions(app_drivers_test PRIVATE
        FAKE_VENDOR_CLI_PATH="$<TARGET_FILE:fake_vendor_cli>"
    )

    add_test(NAME app_drivers_unit COMMAND app_drivers_test --unit)
    set_tests_properties(app_drivers_unit PROPERTIES LABELS unit TIMEOUT 60)

    add_test(NAME app_drivers_stop COMMAND app_drivers_test --stop)
    set_tests_properties(app_drivers_stop PROPERTIES LABELS unit TIMEOUT 60)

    add_test(NAME app_drivers_functional COMMAND app_drivers_test --functional)
    set_tests_properties(app_drivers_functional PROPERTIES LABELS functional TIMEOUT 60)

    # The same source against the library as shipped (no NEXUS_DRIVERS_MOCK_HARNESS): a non-admin Mock session is
    # refused at start and nothing is spawned; the admin seat's still starts.
    add_executable(app_drivers_mock_refused_test drivers_test.cpp)
    target_link_libraries(app_drivers_mock_refused_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_mock_refused_test PRIVATE ${app_drivers_test_warnings})
    target_compile_definitions(app_drivers_mock_refused_test PRIVATE
        FAKE_VENDOR_CLI_PATH="$<TARGET_FILE:fake_vendor_cli>"
    )
    # The Grok child batch (nexus_child_batch): state, ledger, restart, end reasons, worker session/new.
    add_executable(app_drivers_grok_batch_test grok_batch_test.cpp)
    target_link_libraries(app_drivers_grok_batch_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_grok_batch_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_grok_batch COMMAND app_drivers_grok_batch_test)
    set_tests_properties(app_drivers_grok_batch PROPERTIES LABELS unit TIMEOUT 60)

    # Keeping each vendor CLI up to date (vendor_update.h): the book and the steps over a fake vendor; one test per
    # group, so they run in parallel.
    add_executable(app_drivers_vendor_update_test vendor_update_test.cpp)
    target_link_libraries(app_drivers_vendor_update_test PRIVATE nexus_app_drivers_base)
    target_compile_options(app_drivers_vendor_update_test PRIVATE ${app_drivers_test_warnings})
    foreach(group versions engine steps text places)
        add_test(NAME app_drivers_vendor_update_${group} COMMAND app_drivers_vendor_update_test ${group})
        set_tests_properties(app_drivers_vendor_update_${group} PROPERTIES LABELS unit TIMEOUT 60)
    endforeach()
    # The server's half (vendor_update_service.h): the tick, the start gate, the book, the narrowed run port.
    add_executable(app_drivers_vendor_update_service_test vendor_update_service_test.cpp)
    target_link_libraries(app_drivers_vendor_update_service_test PRIVATE nexus_app_drivers_base)
    target_compile_options(app_drivers_vendor_update_service_test PRIVATE ${app_drivers_test_warnings})
    foreach(group cycle gate unended book narrow)
        add_test(NAME app_drivers_vendor_update_service_${group} COMMAND app_drivers_vendor_update_service_test ${group})
        set_tests_properties(app_drivers_vendor_update_service_${group} PROPERTIES LABELS unit TIMEOUT 60)
    endforeach()

    # The real file ports of a vendor update (vendor_update_posix.h) on a real filesystem, and update() and recover()
    # over them with a fake run and canary: Claude's, Codex's and a plain file's shapes, in a directory of its own in
    # the working directory. POSIX only: on Windows the ports refuse.
    if(NOT WIN32)
        add_executable(app_drivers_vendor_update_posix_test vendor_update_posix_test.cpp)
        target_link_libraries(app_drivers_vendor_update_posix_test PRIVATE nexus_app_drivers_base)
        target_compile_options(app_drivers_vendor_update_posix_test PRIVATE ${app_drivers_test_warnings})
        add_test(NAME app_drivers_vendor_update_posix COMMAND app_drivers_vendor_update_posix_test)
        set_tests_properties(app_drivers_vendor_update_posix PROPERTIES LABELS functional TIMEOUT 60
            WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
    endif()

    # gzip, DEFLATE and ustar read from memory (inflate.h): Python-made vectors, built streams, every refusal.
    add_executable(app_drivers_inflate_test inflate_test.cpp)
    target_link_libraries(app_drivers_inflate_test PRIVATE nexus_app_drivers_base)
    target_compile_options(app_drivers_inflate_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_inflate COMMAND app_drivers_inflate_test)
    set_tests_properties(app_drivers_inflate PROPERTIES LABELS unit TIMEOUT 60)

    # nexus's own fetch of Codex (vendor_fetch.h): a fake network, files only in the test's own directory.
    if(NOT WIN32)
        add_executable(app_drivers_vendor_fetch_test vendor_fetch_test.cpp)
        target_link_libraries(app_drivers_vendor_fetch_test PRIVATE nexus_app_drivers_base)
        target_compile_options(app_drivers_vendor_fetch_test PRIVATE ${app_drivers_test_warnings})
        foreach(group release archive place port)
            add_test(NAME app_drivers_vendor_fetch_${group} COMMAND app_drivers_vendor_fetch_test ${group})
            set_tests_properties(app_drivers_vendor_fetch_${group} PROPERTIES LABELS unit TIMEOUT 60)
        endforeach()
    endif()

    add_test(NAME app_drivers_mock_refused COMMAND app_drivers_mock_refused_test --mock-refused)
    set_tests_properties(app_drivers_mock_refused PROPERTIES LABELS unit TIMEOUT 60)

    # v1's shared driver cases (tests/driver/*_cases.json), ported from drivers/rpc/test_{health,subagent_limit}_cases.py:
    # the same corpora, answered by the C++ drivers for every harness (card c-drivers-py).
    add_executable(app_drivers_cases_test driver_cases_test.cpp)
    target_link_libraries(app_drivers_cases_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_cases_test PRIVATE ${app_drivers_test_warnings})
    target_compile_definitions(app_drivers_cases_test PRIVATE
        NEXUS_DRIVER_CASES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/driver"
    )
    add_test(NAME app_drivers_cases COMMAND app_drivers_cases_test)
    set_tests_properties(app_drivers_cases PROPERTIES LABELS unit TIMEOUT 60)

    # Renewing a Claude sign-in, part one (claude_renewal.cpp): the CLI's OAuth settings read as v1 #2140 reads them
    # (Claude Code 2.1.353), when a renewal is due, the endpoint's answer classified, and the harness update's check.
    # Files only in a directory of its own in the working directory; no network, no real time, no process.
    add_executable(app_drivers_claude_renewal_test claude_renewal_test.cpp)
    target_link_libraries(app_drivers_claude_renewal_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_claude_renewal_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_claude_renewal COMMAND app_drivers_claude_renewal_test)
    set_tests_properties(app_drivers_claude_renewal PROPERTIES LABELS unit TIMEOUT 60)

    # /restart of one AI (restart.cpp): the stop path, then a fresh driver; never refused; a sign-in hold stands.
    add_executable(app_drivers_restart_test restart_test.cpp)
    target_link_libraries(app_drivers_restart_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_restart_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_restart COMMAND app_drivers_restart_test)
    set_tests_properties(app_drivers_restart PROPERTIES LABELS unit TIMEOUT 60)

    # Usage limits as in v1.0.80 (roadmap 2.8): one test per v1 case, those v2 does not meet yet marked with why.
    include(${CMAKE_CURRENT_SOURCE_DIR}/limits_credits.cmake)
endif()
