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

# Swap row 3.10: the upgrade drain's trace walk (models/AppUpgradeDrainTrace.tla).
add_executable(app_drivers_owed_work_walk owed_work_walk.cpp)
target_link_libraries(app_drivers_owed_work_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_owed_work_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_upgrade_drain_walk upgrade_drain_walk.cpp)
target_link_libraries(app_drivers_upgrade_drain_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_upgrade_drain_walk PRIVATE ${app_drivers_test_warnings})

# The Grok child batch's trace walk (models/GrokChildBatchTrace.tla).
add_executable(app_drivers_grok_batch_walk grok_batch_walk.cpp)
target_link_libraries(app_drivers_grok_batch_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_grok_batch_walk PRIVATE ${app_drivers_test_warnings})

# The goal a session shows: its trace walk (models/AppSessionGoalTrace.tla).
add_executable(app_drivers_session_goal_walk session_goal_walk.cpp)
target_link_libraries(app_drivers_session_goal_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_session_goal_walk PRIVATE ${app_drivers_test_warnings})
# The guards' hook calls' trace walk over the real HookCallLedger (models/HookCallsTrace.tla).
add_executable(app_drivers_hook_calls_walk hook_calls_walk.cpp)
target_link_libraries(app_drivers_hook_calls_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_hook_calls_walk PRIVATE ${app_drivers_test_warnings})

# The usage book's trace walk (models/UsageBookTrace.tla).
add_executable(app_drivers_usage_book_walk usage_book_walk.cpp)
target_link_libraries(app_drivers_usage_book_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_usage_book_walk PRIVATE ${app_drivers_test_warnings})

if(APP_DRIVERS_TESTS)
    add_executable(muse_terminal_test muse_terminal_test.cpp)
    target_link_libraries(muse_terminal_test PRIVATE nexus_app_drivers)
    target_compile_options(muse_terminal_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME muse_terminal_unit COMMAND muse_terminal_test)
    set_tests_properties(muse_terminal_unit PROPERTIES LABELS unit TIMEOUT 60)

    # Row 2.3, the adapter's part: the session-open's answer binds the id; an ACP load's replay is dropped.
    add_executable(app_drivers_session_open_test session_open_test.cpp)
    target_link_libraries(app_drivers_session_open_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_session_open_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_session_open COMMAND app_drivers_session_open_test)
    set_tests_properties(app_drivers_session_open PROPERTIES LABELS unit TIMEOUT 60)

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

    # Swap row 3.10: an upgrade's drain over the real session manager (upgrade_drain.h).
    add_executable(app_drivers_upgrade_drain_test upgrade_drain_test.cpp)
    target_link_libraries(app_drivers_upgrade_drain_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_upgrade_drain_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_upgrade_drain_test COMMAND app_drivers_upgrade_drain_test)
    set_tests_properties(app_drivers_upgrade_drain_test PROPERTIES LABELS unit TIMEOUT 60
                         FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")

    add_test(NAME app_drivers_midturn_restart COMMAND app_drivers_test --midturn-restart)
    set_tests_properties(app_drivers_midturn_restart PROPERTIES LABELS unit TIMEOUT 60)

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

    # The admin AI's shell guards in the drivers (hook_calls.h): the wire, the ledger, a session on the mock host.
    add_executable(app_drivers_hook_calls_test hook_calls_test.cpp)
    target_link_libraries(app_drivers_hook_calls_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_hook_calls_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_hook_calls COMMAND app_drivers_hook_calls_test)
    set_tests_properties(app_drivers_hook_calls PROPERTIES LABELS unit TIMEOUT 60)

    add_test(NAME app_drivers_mock_refused COMMAND app_drivers_mock_refused_test --mock-refused)
    set_tests_properties(app_drivers_mock_refused PROPERTIES LABELS unit TIMEOUT 60)

    # Row 1.16 part 2: the standing instructions and memory index as v1 composes and hands them over.
    add_executable(app_drivers_startup_text_test startup_text_test.cpp)
    target_link_libraries(app_drivers_startup_text_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_startup_text_test PRIVATE ${app_drivers_test_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_startup_text)
    add_test(NAME app_drivers_startup_text COMMAND app_drivers_startup_text_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_startup_text)
    set_tests_properties(app_drivers_startup_text PROPERTIES LABELS unit TIMEOUT 60)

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

    # Each child agent's label, model and effort, per harness, and the rows `who` reads (child_rows.h).
    add_executable(app_drivers_child_agents_test child_agents_test.cpp)
    target_link_libraries(app_drivers_child_agents_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_child_agents_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_child_agents COMMAND app_drivers_child_agents_test)
    set_tests_properties(app_drivers_child_agents PROPERTIES LABELS unit TIMEOUT 60)

    # Where the turns, wakes, limits, steers and the upgrade's drain meet one another (rows 2.7, 2.8, 2.10, 3.10).
    add_executable(app_drivers_crossings_test crossings_test.cpp)
    target_link_libraries(app_drivers_crossings_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_crossings_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_crossings COMMAND app_drivers_crossings_test)
    set_tests_properties(app_drivers_crossings PROPERTIES LABELS unit TIMEOUT 60)

    # What a server's restart left owed starts by itself, once, and never on a stopped AI (row 2.9).
    add_executable(app_drivers_owed_work_test owed_work_test.cpp)
    target_link_libraries(app_drivers_owed_work_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_owed_work_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_owed_work COMMAND app_drivers_owed_work_test)
    set_tests_properties(app_drivers_owed_work PROPERTIES LABELS unit TIMEOUT 60)

    # A session that breaks while the server runs carries on by itself (recovery.h).
    add_executable(app_drivers_recovery_test recovery_test.cpp)
    target_link_libraries(app_drivers_recovery_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_recovery_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_recovery COMMAND app_drivers_recovery_test)
    set_tests_properties(app_drivers_recovery PROPERTIES LABELS unit TIMEOUT 60)

    # Both halves of a POSIX spawn's process-group handshake (process_group.h), with stand-ins for setpgid.
    add_executable(app_drivers_process_group_test process_group_test.cpp)
    target_link_libraries(app_drivers_process_group_test PRIVATE nexus_app_drivers_base)
    target_compile_options(app_drivers_process_group_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_process_group COMMAND app_drivers_process_group_test)
    set_tests_properties(app_drivers_process_group PROPERTIES LABELS unit TIMEOUT 60)

    # Requests from the agent are answered (swap row 2.4): permission and approval by v1.0.80's policy, anything else
    # refused at once, for each of the five harnesses, through the adapter and through the session manager.
    add_executable(app_drivers_agent_requests_test agent_requests_test.cpp)
    target_link_libraries(app_drivers_agent_requests_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_agent_requests_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_agent_requests COMMAND app_drivers_agent_requests_test)
    set_tests_properties(app_drivers_agent_requests PROPERTIES LABELS unit TIMEOUT 60)

    # The drivers' signing calls: published vectors, ML-DSA-65 answers pinned from before they called core/crypto.
    add_executable(app_drivers_pq_sign_test pq_sign_test.cpp)
    target_link_libraries(app_drivers_pq_sign_test PRIVATE nexus_app_drivers_base)
    target_compile_options(app_drivers_pq_sign_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_pq_sign COMMAND app_drivers_pq_sign_test)
    set_tests_properties(app_drivers_pq_sign PROPERTIES LABELS unit TIMEOUT 60)

    # Usage per account in the store (usage_book.h), across restarts; fed by the session manager's Mock driver (admin seat).
    add_executable(app_drivers_usage_book_test usage_book_test.cpp)
    target_link_libraries(app_drivers_usage_book_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_usage_book_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_usage_book COMMAND app_drivers_usage_book_test)
    set_tests_properties(app_drivers_usage_book PROPERTIES LABELS unit TIMEOUT 60)

    # Renewing a Claude sign-in, part one (claude_renewal.cpp): the CLI's OAuth settings read as v1 #2140 reads them
    # (Claude Code 2.1.353), when a renewal is due, the endpoint's answer classified, and the harness update's check.
    # Files only in a directory of its own in the working directory; no network, no real time, no process.
    add_executable(app_drivers_claude_renewal_test claude_renewal_test.cpp)
    target_link_libraries(app_drivers_claude_renewal_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_claude_renewal_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_claude_renewal COMMAND app_drivers_claude_renewal_test)
    set_tests_properties(app_drivers_claude_renewal PROPERTIES LABELS unit TIMEOUT 60)

    # Swap row 1.16 part 3 (rooms.cpp): the Grok profiles and the Antigravity room, each file v1.0.80's byte for byte,
    # written by start_driver inside the account home only, links refused. Files only in a directory of its own in the
    # working directory; no network, no real time, no process. POSIX file modes and links: not on Windows.
    if(NOT WIN32)
        add_executable(app_drivers_rooms_test rooms_test.cpp)
        target_link_libraries(app_drivers_rooms_test PRIVATE nexus_app_drivers)
        target_compile_options(app_drivers_rooms_test PRIVATE ${app_drivers_test_warnings})
        add_test(NAME app_drivers_rooms COMMAND app_drivers_rooms_test)
        set_tests_properties(app_drivers_rooms PROPERTIES LABELS unit TIMEOUT 60)
    endif()

    # Row 3.8 (after-commit): a failed preempt yield, a refused account release, and the exactness of a failed turn's
    # undo. MemFs and scripted hosts only.
    add_executable(app_drivers_after_commit_test after_commit_test.cpp)
    target_link_libraries(app_drivers_after_commit_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_after_commit_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_after_commit COMMAND app_drivers_after_commit_test)
    set_tests_properties(app_drivers_after_commit PROPERTIES LABELS unit TIMEOUT 60)

    # /restart of one AI (restart.cpp): the stop path, then a fresh driver; never refused; a sign-in hold stands.
    # Row 5.3: a queued prompt whose transcript entry is written already opens its turn with no second entry.
    add_executable(app_drivers_queued_shown_test queued_shown_test.cpp)
    target_link_libraries(app_drivers_queued_shown_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_queued_shown_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_queued_shown COMMAND app_drivers_queued_shown_test)
    set_tests_properties(app_drivers_queued_shown PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(app_drivers_restart_test restart_test.cpp)
    target_link_libraries(app_drivers_restart_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_restart_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_restart COMMAND app_drivers_restart_test)
    set_tests_properties(app_drivers_restart PROPERTIES LABELS unit TIMEOUT 60)

    # The goal a session shows is the one its harness holds (session_goal.cpp).
    add_executable(app_drivers_session_goal_test session_goal_test.cpp)
    target_link_libraries(app_drivers_session_goal_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_session_goal_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_session_goal COMMAND app_drivers_session_goal_test)
    set_tests_properties(app_drivers_session_goal PROPERTIES LABELS unit TIMEOUT 60)

    # Usage limits as in v1.0.80 (roadmap 2.8): one test per v1 case, those v2 does not meet yet marked with why.
    include(${CMAKE_CURRENT_SOURCE_DIR}/limits_credits.cmake)
endif()
