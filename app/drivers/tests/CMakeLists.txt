if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(app_drivers_test_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_drivers_test_warnings /W4 /WX /permissive- /utf-8 /w44061 /w44062)
    endif()
else()
    set(app_drivers_test_warnings -Wall -Wextra -Wpedantic -Wswitch-enum -Werror)
endif()

# How a session's transcript is kept: its trace walk (models/AppSessionRecordTrace.tla).
add_executable(app_drivers_session_record_walk session_record_walk.cpp)
target_link_libraries(app_drivers_session_record_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_session_record_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_walk drivers_walk.cpp)
target_link_libraries(app_drivers_walk PRIVATE nexus_app_drivers_mock_on)
target_compile_options(app_drivers_walk PRIVATE ${app_drivers_test_warnings})

add_executable(app_drivers_conversation_walk vendor_conversation_walk.cpp)
target_link_libraries(app_drivers_conversation_walk PRIVATE nexus_app_drivers)
target_include_directories(app_drivers_conversation_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../core/tests)
target_compile_options(app_drivers_conversation_walk PRIVATE ${app_drivers_test_warnings})
# The Muse approvals' trace walk (models/MuseApprovalsTrace.tla).
add_executable(app_drivers_muse_approvals_walk muse_approvals_walk.cpp)
target_link_libraries(app_drivers_muse_approvals_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_muse_approvals_walk PRIVATE ${app_drivers_test_warnings})

# The sign-in walk (models/AppDriversSignInTrace.tla; row 2.5).
add_executable(app_drivers_sign_in_walk sign_in_walk.cpp)
target_link_libraries(app_drivers_sign_in_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_sign_in_walk PRIVATE ${app_drivers_test_warnings})

# The walk of a login the network cut (models/AppDriversLoginReachTrace.tla).
add_executable(app_drivers_login_reach_walk login_reach_walk.cpp)
target_link_libraries(app_drivers_login_reach_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_login_reach_walk PRIVATE ${app_drivers_test_warnings})

# The Codex boot walk (models/CodexBootTrace.tla; row 2.5 part 3: the account read before the thread).
add_executable(app_drivers_codex_boot_walk codex_boot_walk.cpp)
target_link_libraries(app_drivers_codex_boot_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_codex_boot_walk PRIVATE ${app_drivers_test_warnings})

# Swap row 3.10: the upgrade drain's trace walk (models/AppUpgradeDrainTrace.tla).
add_executable(app_drivers_owed_work_walk owed_work_walk.cpp)
target_link_libraries(app_drivers_owed_work_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_owed_work_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_upgrade_drain_walk upgrade_drain_walk.cpp)
target_link_libraries(app_drivers_upgrade_drain_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_upgrade_drain_walk PRIVATE ${app_drivers_test_warnings})

# Muse's connection to its nexus tools: its trace walk (models/MuseToolLinkTrace.tla).
add_executable(app_drivers_tool_link_walk tool_link_walk.cpp)
target_link_libraries(app_drivers_tool_link_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_tool_link_walk PRIVATE ${app_drivers_test_warnings})

# A Muse host's start: its trace walk (models/MuseHostTrace.tla).
add_executable(app_drivers_muse_host_walk muse_host_walk.cpp)
target_link_libraries(app_drivers_muse_host_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_muse_host_walk PRIVATE ${app_drivers_test_warnings})

# Codex, Grok and Muse: messages steered into a turn that may be over, and the turns Codex and Muse begin themselves
# (harness_own_turn.cpp): their trace walks (models/HarnessSteersTrace.tla, HarnessOwnTurnTrace.tla).
foreach(walk harness_steers harness_own_turn muse_result)
    add_executable(app_drivers_${walk}_walk ${walk}_walk.cpp)
    target_link_libraries(app_drivers_${walk}_walk PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_${walk}_walk PRIVATE ${app_drivers_test_warnings})
endforeach()

add_executable(app_drivers_deferred_person_walk deferred_person_walk.cpp)
target_link_libraries(app_drivers_deferred_person_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_deferred_person_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_deferred_person_acp_walk deferred_person_acp_walk.cpp)
target_link_libraries(app_drivers_deferred_person_acp_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_deferred_person_acp_walk PRIVATE ${app_drivers_test_warnings})

# The person's empty Enter with prompts queued: its trace walk (models/AppTakeQueueTrace.tla).
add_executable(app_drivers_driver_ending_walk driver_ending_walk.cpp)
target_include_directories(app_drivers_driver_ending_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../..)
target_compile_options(app_drivers_driver_ending_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_take_queue_walk take_queue_walk.cpp)
target_link_libraries(app_drivers_take_queue_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_take_queue_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_limit_moves_walk limit_moves_walk.cpp)
target_link_libraries(app_drivers_limit_moves_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_limit_moves_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_session_account_walk session_account_walk.cpp)
target_link_libraries(app_drivers_session_account_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_session_account_walk PRIVATE ${app_drivers_test_warnings})

# The Grok child batch's trace walk (models/GrokChildBatchTrace.tla).
add_executable(app_drivers_grok_batch_walk grok_batch_walk.cpp)
target_link_libraries(app_drivers_grok_batch_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_grok_batch_walk PRIVATE ${app_drivers_test_warnings})

# The question for Codex's models: its trace walk (models/AppCatalogAskTrace.tla).
add_executable(app_drivers_catalog_ask_walk catalog_ask_walk.cpp)
target_link_libraries(app_drivers_catalog_ask_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_catalog_ask_walk PRIVATE ${app_drivers_test_warnings})

# The goal a session shows: its trace walk (models/AppSessionGoalTrace.tla).
add_executable(app_drivers_goal_command_walk goal_command_walk.cpp)
target_link_libraries(app_drivers_goal_command_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_goal_command_walk PRIVATE ${app_drivers_test_warnings})
add_executable(app_drivers_session_goal_walk session_goal_walk.cpp)
target_link_libraries(app_drivers_session_goal_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_session_goal_walk PRIVATE ${app_drivers_test_warnings})
# The guards' hook calls' trace walk over the real HookCallLedger (models/HookCallsTrace.tla).
add_executable(app_drivers_hook_calls_walk hook_calls_walk.cpp)
target_link_libraries(app_drivers_hook_calls_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_hook_calls_walk PRIVATE ${app_drivers_test_warnings})

# The walk over the turns Grok begins itself (models/GrokOwnTurnTrace.tla).
add_executable(app_drivers_grok_own_turn_walk grok_own_turn_walk.cpp)
target_link_libraries(app_drivers_grok_own_turn_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_grok_own_turn_walk PRIVATE ${app_drivers_test_warnings})

# Muse's spawn calls' trace walk (models/MuseSpawnsTrace.tla).
add_executable(app_drivers_muse_spawns_walk muse_spawns_walk.cpp)
target_link_libraries(app_drivers_muse_spawns_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_muse_spawns_walk PRIVATE ${app_drivers_test_warnings})

# Keeping each vendor CLI up to date: the trace walk (models/VendorUpdateTrace.tla).
add_executable(app_drivers_vendor_update_walk vendor_update_walk.cpp)
target_link_libraries(app_drivers_vendor_update_walk PRIVATE nexus_app_drivers_base)
target_compile_options(app_drivers_vendor_update_walk PRIVATE ${app_drivers_test_warnings})

# The walk over prompts that wait for their pictures (models/PromptImagesTrace.tla).
add_executable(app_drivers_prompt_images_walk prompt_images_walk.cpp)
target_link_libraries(app_drivers_prompt_images_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_prompt_images_walk PRIVATE ${app_drivers_test_warnings})

# The usage book's trace walk (models/UsageBookTrace.tla).
add_executable(app_drivers_usage_book_walk usage_book_walk.cpp)
target_link_libraries(app_drivers_usage_book_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_usage_book_walk PRIVATE ${app_drivers_test_warnings})

# The walk over a prompt Grok refuses (ported without models/GrokRefusalTrace.tla).
add_executable(app_drivers_grok_refusal_walk grok_refusal_walk.cpp)
target_link_libraries(app_drivers_grok_refusal_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_grok_refusal_walk PRIVATE ${app_drivers_test_warnings})

# What a driver started and what became of it (ended_work.h, driver_jobs.cpp): its trace walk over the real manager
# (models/AppEndedWorkTrace.tla).
add_executable(app_drivers_ended_work_walk ended_work_walk.cpp)
target_link_libraries(app_drivers_ended_work_walk PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_ended_work_walk PRIVATE ${app_drivers_test_warnings})

if(APP_DRIVERS_TESTS)
    # The same, in units and on real processes: background jobs in groups of their own end with their driver.
    add_executable(app_drivers_ended_work_test ended_work_test.cpp)
    target_link_libraries(app_drivers_ended_work_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_ended_work_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_ended_work COMMAND app_drivers_ended_work_test --unit)
    set_tests_properties(app_drivers_ended_work PROPERTIES LABELS unit TIMEOUT 60)
    if(NOT WIN32)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_ended_work)
        add_test(NAME app_drivers_ended_work_functional COMMAND app_drivers_ended_work_test --functional
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_ended_work)
        set_tests_properties(app_drivers_ended_work_functional PROPERTIES LABELS functional TIMEOUT 60)
    endif()
endif()

if(APP_DRIVERS_TESTS)
    # What Grok and Antigravity say when an account is out, throttled or not verified, and what is only a failed turn.
    # Ported without groks_own_turn_can_be_refused_too (needs Grok's own turns, rowan/v2-tools-whole).
    add_executable(app_drivers_acp_refusals_test acp_refusals_test.cpp)
    target_link_libraries(app_drivers_acp_refusals_test PRIVATE nexus_app_drivers)
    target_compile_definitions(app_drivers_acp_refusals_test PRIVATE
                               NEXUS_RPC_FIXTURES="${PROJECT_SOURCE_DIR}/../../drivers/rpc/fixtures")
    target_compile_options(app_drivers_acp_refusals_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_acp_refusals COMMAND app_drivers_acp_refusals_test)
    set_tests_properties(app_drivers_acp_refusals PROPERTIES LABELS unit TIMEOUT 60)
    # The walk over a prompt Grok refuses: no GrokRefusalTrace.tla checks its trace yet, so this is only the walk
    # completing (seeded): every refusal-flow operation it tries must succeed, or it exits nonzero.
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/grok_refusal_walk)
    add_test(NAME app_drivers_grok_refusal_walk COMMAND app_drivers_grok_refusal_walk 1 120 GrokRefusalTraceData.tla
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/grok_refusal_walk)
    set_tests_properties(app_drivers_grok_refusal_walk PROPERTIES LABELS unit TIMEOUT 60)
    # v1's read of the verification link from Cloud Code, not in v2 yet: expected to fail at that check alone.
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/acp_refusals_cloud_code_link)
    add_test(NAME app_drivers_acp_refusals_cloud_code_link COMMAND app_drivers_acp_refusals_test cloud_code_link
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/acp_refusals_cloud_code_link)
    set_tests_properties(app_drivers_acp_refusals_cloud_code_link PROPERTIES LABELS unit TIMEOUT 60
                         PASS_REGULAR_EXPRESSION "ACP_REFUSALS cloud_code_link V1-NOT-MET"
                         FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")

    # Muse's spawn calls (muse_spawns.h): a failed spawn's child, tied calls, the stuck line, through the adapter.
    add_executable(app_drivers_muse_spawns_test muse_spawns_test.cpp)
    target_link_libraries(app_drivers_muse_spawns_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_muse_spawns_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_muse_spawns COMMAND app_drivers_muse_spawns_test)
    set_tests_properties(app_drivers_muse_spawns PROPERTIES LABELS unit TIMEOUT 60)
    # The read of a Muse session's log before a resume (muse_resume_read.h): the driver's log alone. It writes only
    # under its own working directory.
    add_executable(app_drivers_muse_resume_read_test muse_resume_read_test.cpp)
    target_link_libraries(app_drivers_muse_resume_read_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_muse_resume_read_test PRIVATE ${app_drivers_test_warnings})
    set(resume_read_dir ${CMAKE_CURRENT_BINARY_DIR}/muse_resume_read)
    file(MAKE_DIRECTORY ${resume_read_dir})
    add_test(NAME app_drivers_muse_resume_read COMMAND app_drivers_muse_resume_read_test
             WORKING_DIRECTORY ${resume_read_dir})
    set_tests_properties(app_drivers_muse_resume_read PROPERTIES LABELS unit TIMEOUT 60)
    # Each seed the trace checks run (models/CMakeLists.txt) reaches every case the passing trace must hold. Each runs
    # in a directory of its own, where it writes its trace.
    foreach(seed 1 2 3)
        set(walk_dir ${CMAKE_CURRENT_BINARY_DIR}/muse_spawns_walk_reach_${seed})
        file(MAKE_DIRECTORY ${walk_dir})
        add_test(NAME app_drivers_muse_spawns_walk_reach_${seed}
                 COMMAND app_drivers_muse_spawns_walk ${seed} 600 MuseSpawnsTraceData.tla --reach
                 WORKING_DIRECTORY ${walk_dir})
        set_tests_properties(app_drivers_muse_spawns_walk_reach_${seed} PROPERTIES LABELS unit TIMEOUT 60)
    endforeach()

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

    add_executable(app_drivers_harness_name_test harness_name_test.cpp)
    target_link_libraries(app_drivers_harness_name_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_harness_name_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_harness_name COMMAND app_drivers_harness_name_test)
    set_tests_properties(app_drivers_harness_name PROPERTIES LABELS unit TIMEOUT 60)

    add_executable(app_drivers_claude_title_test claude_title_test.cpp)
    target_link_libraries(app_drivers_claude_title_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_claude_title_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_claude_title COMMAND app_drivers_claude_title_test)
    set_tests_properties(app_drivers_claude_title PROPERTIES LABELS unit TIMEOUT 60)

    # Muse's nexus tools after a call that passed Muse's own limit (tool_link.h); the AI's words are v1's cases.
    add_executable(app_drivers_tool_link_test tool_link_test.cpp)
    target_link_libraries(app_drivers_tool_link_test PRIVATE nexus_app_drivers)
    target_compile_definitions(app_drivers_tool_link_test PRIVATE
                               NEXUS_TOOL_LINK_CASES="${PROJECT_SOURCE_DIR}/../../tests/driver/tool_link_cases.json")
    target_compile_options(app_drivers_tool_link_test PRIVATE ${app_drivers_test_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_tool_link)
    add_test(NAME app_drivers_tool_link COMMAND app_drivers_tool_link_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_tool_link)
    set_tests_properties(app_drivers_tool_link PROPERTIES LABELS unit TIMEOUT 60)

    # What nexus writes to a Muse host, against the recorded requests v1's Muse took (muse_host.cpp).
    add_executable(app_drivers_muse_host_test muse_host_test.cpp)
    target_link_libraries(app_drivers_muse_host_test PRIVATE nexus_app_drivers)
    target_compile_definitions(app_drivers_muse_host_test PRIVATE
                               NEXUS_RPC_FIXTURES="${PROJECT_SOURCE_DIR}/../../drivers/rpc/fixtures")
    target_compile_options(app_drivers_muse_host_test PRIVATE ${app_drivers_test_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_muse_host)
    add_test(NAME app_drivers_muse_host COMMAND app_drivers_muse_host_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_muse_host)
    set_tests_properties(app_drivers_muse_host PROPERTIES LABELS unit TIMEOUT 60)

    # What a harness says of a turn's end: an ACP prompt cut short is no finished turn.
    add_executable(app_drivers_turn_accounting_test turn_accounting_test.cpp)
    target_link_libraries(app_drivers_turn_accounting_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_turn_accounting_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_turn_accounting COMMAND app_drivers_turn_accounting_test)
    set_tests_properties(app_drivers_turn_accounting PROPERTIES LABELS unit TIMEOUT 60)

    # A Muse turn's completed agentMessage is its reply text, and no other turn's ever is (v1 backends.py:2962-2965).
    add_executable(muse_reply_test muse_reply_test.cpp)
    target_link_libraries(muse_reply_test PRIVATE nexus_app_drivers)
    target_compile_options(muse_reply_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME muse_reply_unit COMMAND muse_reply_test)
    set_tests_properties(muse_reply_unit PROPERTIES LABELS unit TIMEOUT 60)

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
    # 120 s: on an idle bench it takes 30 s, on hulk 54 to 56 s with nothing else of ours running, and beside the rest of
    # the set 60 s cut it off there twice (2026-12-28). It is the time of a slow machine, not a wait.
    set_tests_properties(app_drivers_unit PROPERTIES LABELS unit TIMEOUT 120)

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

    # How a session is kept in the store, its transcript as a log (session_record.h), and what that costs (run by hand).
    add_executable(app_drivers_session_record_test session_record_test.cpp)
    target_link_libraries(app_drivers_session_record_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_session_record_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_session_record COMMAND app_drivers_session_record_test)
    set_tests_properties(app_drivers_session_record PROPERTIES LABELS unit TIMEOUT 60)
    add_executable(app_drivers_session_record_bench EXCLUDE_FROM_ALL session_record_bench.cpp)
    target_link_libraries(app_drivers_session_record_bench PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_session_record_bench PRIVATE ${app_drivers_test_warnings})

    add_test(NAME app_drivers_functional COMMAND app_drivers_test --functional)
    set_tests_properties(app_drivers_functional PROPERTIES LABELS functional TIMEOUT 60)

    # The entries of a transcript, as v1.0.80 makes them: tool lines, bus messages, answers, compactions (piece D1).
    add_executable(app_drivers_transcript_entries_test transcript_entries_test.cpp)
    target_link_libraries(app_drivers_transcript_entries_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_transcript_entries_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_transcript_entries COMMAND app_drivers_transcript_entries_test)
    set_tests_properties(app_drivers_transcript_entries PROPERTIES LABELS unit TIMEOUT 60)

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

    # Keeping each vendor CLI up to date (vendor_update.h): the book and the steps over a fake vendor; one test per
    # group, so they run in parallel.
    add_executable(app_drivers_vendor_update_test vendor_update_test.cpp)
    target_link_libraries(app_drivers_vendor_update_test PRIVATE nexus_app_drivers_base)
    target_compile_options(app_drivers_vendor_update_test PRIVATE ${app_drivers_test_warnings})
    foreach(group versions engine steps text)
        add_test(NAME app_drivers_vendor_update_${group} COMMAND app_drivers_vendor_update_test ${group})
        set_tests_properties(app_drivers_vendor_update_${group} PROPERTIES LABELS unit TIMEOUT 60)
    endforeach()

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

    # A JSON-RPC harness's answers and own turns where they cross nexus's (harness_own_turn.cpp).
    add_executable(app_drivers_own_turn_test own_turn_test.cpp)
    target_link_libraries(app_drivers_own_turn_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_own_turn_test PRIVATE ${app_drivers_test_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_own_turn)
    add_test(NAME app_drivers_own_turn COMMAND app_drivers_own_turn_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/app_drivers_own_turn)
    set_tests_properties(app_drivers_own_turn PROPERTIES LABELS unit TIMEOUT 60)

    # A prompt's pictures: made to fit, given in each harness's form, and waited for (image_fit.h, prompt_images.cpp).
    add_executable(app_drivers_prompt_images_test prompt_images_test.cpp)
    target_link_libraries(app_drivers_prompt_images_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_prompt_images_test PRIVATE ${app_drivers_test_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/prompt_images)
    add_test(NAME app_drivers_prompt_images COMMAND app_drivers_prompt_images_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/prompt_images)
    set_tests_properties(app_drivers_prompt_images PROPERTIES LABELS unit TIMEOUT 60)

    # A pasted picture read, scaled down and written with no image tool (png_scale.h; v1's png.ts and its cases).
    add_executable(app_drivers_png_scale_test png_scale_test.cpp)
    target_link_libraries(app_drivers_png_scale_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_png_scale_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_png_scale COMMAND app_drivers_png_scale_test)
    set_tests_properties(app_drivers_png_scale PROPERTIES LABELS unit TIMEOUT 60)

    # The turns Grok begins itself, on its recorded traffic (grok_own_turn.cpp).
    add_executable(app_drivers_grok_own_turn_test grok_own_turn_test.cpp)
    target_link_libraries(app_drivers_grok_own_turn_test PRIVATE nexus_app_drivers)
    target_compile_definitions(app_drivers_grok_own_turn_test PRIVATE
                               NEXUS_RPC_FIXTURES="${PROJECT_SOURCE_DIR}/../../drivers/rpc/fixtures")
    target_compile_options(app_drivers_grok_own_turn_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_grok_own_turn COMMAND app_drivers_grok_own_turn_test)
    set_tests_properties(app_drivers_grok_own_turn PROPERTIES LABELS unit TIMEOUT 60)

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

    # Muse approvals left unasked (row 2.4 part 2): decided once from whichever way Muse tells of them, and swept.
    add_executable(app_drivers_muse_approvals_test muse_approvals_test.cpp)
    target_link_libraries(app_drivers_muse_approvals_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_muse_approvals_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_muse_approvals COMMAND app_drivers_muse_approvals_test)
    set_tests_properties(app_drivers_muse_approvals PROPERTIES LABELS unit TIMEOUT 60)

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
    # The same reader on a Claude program that is installed, by hand (claude_settings_check.cpp).
    add_executable(app_drivers_claude_settings_check claude_settings_check.cpp)
    target_link_libraries(app_drivers_claude_settings_check PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_claude_settings_check PRIVATE ${app_drivers_test_warnings})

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

    # What the person wrote is kept when no driver would start, whatever refused it.
    add_executable(app_drivers_refused_start_test refused_start_test.cpp)
    target_link_libraries(app_drivers_refused_start_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_refused_start_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_refused_start COMMAND app_drivers_refused_start_test)
    set_tests_properties(app_drivers_refused_start PROPERTIES LABELS unit TIMEOUT 60)

    # Row 3.8 (after-commit): a failed preempt yield, a refused account release, and the exactness of a failed turn's
    # undo. MemFs and scripted hosts only.
    add_executable(app_drivers_after_commit_test after_commit_test.cpp)
    target_link_libraries(app_drivers_after_commit_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_after_commit_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_after_commit COMMAND app_drivers_after_commit_test)
    set_tests_properties(app_drivers_after_commit PROPERTIES LABELS unit TIMEOUT 60)

    # /restart of one AI (restart.cpp): the stop path, then a fresh driver; never refused; a sign-in hold stands.
    # Row 5.3: a queued prompt whose transcript entry is written already opens its turn with no second entry.
    # v1's summary of a conversation begun afresh, word for word, and when a prompt carries it.
    add_executable(app_drivers_fresh_summary_test fresh_summary_test.cpp)
    target_link_libraries(app_drivers_fresh_summary_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_fresh_summary_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_fresh_summary COMMAND app_drivers_fresh_summary_test)
    set_tests_properties(app_drivers_fresh_summary PROPERTIES LABELS unit TIMEOUT 60)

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

    # Sign-in as v1.0.80 does it (roadmap row 2.5, t-sp-sign-in): one ctest per v1 case (sign_in_test.cpp says where
    # v1 does each). A case v2 fails today is marked below, with why, and passes only by printing its own CHECK_V1
    # line at the check v2 fails today (PASS_REGULAR_EXPRESSION): a failure anywhere else, an abort, a sanitizer's exit
    # or a wrapper's exit code never passes it, and a marked case that starts to pass fails until it is unmarked.
    add_executable(app_drivers_sign_in_test sign_in_test.cpp)
    target_link_libraries(app_drivers_sign_in_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_sign_in_test PRIVATE ${app_drivers_test_warnings})
    set(app_drivers_sign_in_cases
        hold_on_no_credential
        prompts_around_a_cut_turn_keep_their_order
        what_the_network_cut_owes_no_recovery
        a_restart_whose_account_check_is_cut_waits
        held_driver_is_ended
        person_prompt_after_hold_starts_again
        person_prompt_on_the_held_primary_is_refused
        peer_prompt_while_held_is_kept
        wake_while_held_waits
        hold_covers_every_session_on_the_account
        sign_in_releases_every_session_on_the_account
        exactly_one_waiting_prompt_after_sign_in
        sign_in_with_nothing_waiting_starts_nothing
        cut_turn_gets_one_go_on_after_sign_in
        cold_start_keeps_a_turn_cut_by_login_refusal
        stop_cancels_pending_login_recovery
        late_login_failure_does_not_revive_stopped_turn
        waiting_prompt_settles_the_go_on
        output_never_lifts_the_account_hold
        restart_forgets_the_hold
        sign_in_while_out_of_credits_is_not_down
        admin_start_never_passes_a_sign_in_hold
        signin_command_does_not_lift_the_hold
        sign_in_opens_its_turn_on_a_fresh_driver
        a_fresh_drivers_answered_turn_signs_the_account_in
        any_driver_started_after_the_refusal_proves_the_login
        a_clear_in_between_loses_no_proof
        a_turn_with_no_model_answer_proves_nothing
        a_siblings_old_driver_is_replaced_too
        the_replaced_drivers_last_lines_are_dropped
        unreachable_is_not_a_hold
        claude_authentication_failed
        claude_account_refusals
        claude_auth_failed_without_network_is_unreachable
        claude_limits_are_not_sign_in
        rpc_session_refusal_grok
        rpc_session_refusal_antigravity
        rpc_session_refusal_muse
        rpc_refusal_other_words_is_not_sign_in
        rpc_prompt_refusal_is_not_sign_in
        rpc_refusal_without_network_is_unreachable
        rpc_refusal_is_believed_once_the_provider_answers
        rpc_refusal_the_network_explains_is_tried_again
        a_restart_cut_by_the_network_ends_though_the_account_is_signed_out
        rpc_refusal_whose_stderr_names_the_network
        codex_account_read_signed_out
        codex_chatgpt_account_is_signed_in
        muse_account_read_signed_out
        muse_uncertain_subscription_keeps_the_login
        grok_free_tier
        antigravity_free_tier
        paid_tiers_are_signed_in
        antigravity_verification_is_not_sign_in
        codex_account_read_error_keeps_the_login
        codex_account_read_unreachable_keeps_the_login
        codex_account_kinds
        codex_account_read_never_answered
        codex_account_answer_by_its_id_only
        codex_sign_in_reads_the_account_again
        codex_sign_in_sends_the_oldest_prompt
        muse_account_read_answers
        grok_billing_answers
        failed_check_ends_the_driver
        account_check_never_answered
        restart_while_a_check_waits
        sign_in_lifts_the_hold_of_failed_starts
        nothing_is_read_after_a_failed_check
        a_siblings_refusal_holds_other_ais_mail
        a_check_failed_at_the_start_is_a_failed_start
        a_missing_login_is_no_failed_start
        sign_in_frees_a_sibling_held_after_failed_starts
        a_refusal_of_no_turn_strands_no_prompt
        child_agents_of_a_refused_driver_are_told_of
        a_stop_while_codex_reads_its_account
        a_restart_while_codex_reads_its_account
        a_late_answer_is_not_the_new_accounts)
    # What v2 does not do yet, each case with why.
    set(app_drivers_sign_in_expected_fail
        # The held driver is left running: ending it waits for row 2.6 (a message starts a driver that is merely not
        # running); ended now, other AIs' mail would be refused for good after the sign-in.
        held_driver_is_ended
        # v1's hub refuses the person's prompt on the primary chat of a signed-out account, whose sign-in card is the way
        # out. v2 runs no sign-in yet (row 2.5 part 4), so the prompt tries the login again (sign_in.cpp).
        person_prompt_on_the_held_primary_is_refused)
    foreach(case IN LISTS app_drivers_sign_in_cases)
        add_test(NAME app_drivers_sign_in_${case} COMMAND app_drivers_sign_in_test ${case})
        set_tests_properties(app_drivers_sign_in_${case} PROPERTIES LABELS unit TIMEOUT 60)
    endforeach()
    list(JOIN app_drivers_sign_in_cases "," app_drivers_sign_in_list)
    add_test(NAME app_drivers_sign_in_list COMMAND app_drivers_sign_in_test --check-list "${app_drivers_sign_in_list}")
    set_tests_properties(app_drivers_sign_in_list PROPERTIES LABELS unit TIMEOUT 60)
    foreach(case IN LISTS app_drivers_sign_in_expected_fail)
        if(NOT case IN_LIST app_drivers_sign_in_cases)
            message(FATAL_ERROR "app_drivers_sign_in: ${case} is marked to fail but is no case")
        endif()
        # Passes only on the case's own CHECK_V1 line: never on an abort, a sanitizer's exit or a wrapper's code.
        # PASS_REGULAR_EXPRESSION ignores the exit code, and LeakSanitizer reports at exit, after that line: a
        # sanitizer's report fails the case whatever it printed before.
        set_tests_properties(app_drivers_sign_in_${case} PROPERTIES
                             PASS_REGULAR_EXPRESSION "V1 BEHAVIOUR NOT MET \\[${case}\\]"
                             FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")
    endforeach()

    # The person's empty Enter with prompts queued, and a model or effort set without a word.
    # A session put on another account, and one set aside when it is closed or loaded (session_account.cpp).
    add_executable(app_drivers_session_account_test session_account_test.cpp)
    target_link_libraries(app_drivers_session_account_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_session_account_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_session_account COMMAND app_drivers_session_account_test)
    set_tests_properties(app_drivers_session_account PROPERTIES LABELS unit TIMEOUT 60)
    # A session at a usage limit or a model's limit goes on, once (limit_moves.cpp).
    add_executable(app_drivers_limit_moves_test limit_moves_test.cpp)
    target_link_libraries(app_drivers_limit_moves_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_limit_moves_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_limit_moves COMMAND app_drivers_limit_moves_test)
    set_tests_properties(app_drivers_limit_moves PROPERTIES LABELS unit TIMEOUT 60)
    # Codex without nexus's tools: the turn fails, and what it was asked goes to a fresh driver.
    add_executable(app_drivers_codex_tools_failed_test codex_tools_failed_test.cpp)
    target_link_libraries(app_drivers_codex_tools_failed_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_codex_tools_failed_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_codex_tools_failed COMMAND app_drivers_codex_tools_failed_test)
    set_tests_properties(app_drivers_codex_tools_failed PROPERTIES LABELS unit TIMEOUT 60)
    # When a limit resets, from Claude's words (reset_words.h).
    add_executable(app_drivers_reset_words_test reset_words_test.cpp)
    target_link_libraries(app_drivers_reset_words_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_reset_words_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_reset_words COMMAND app_drivers_reset_words_test)
    set_tests_properties(app_drivers_reset_words PROPERTIES LABELS unit TIMEOUT 60)
    # The person's /compact (session_account.cpp compact_session).
    add_executable(app_drivers_session_compact_test session_compact_test.cpp)
    target_link_libraries(app_drivers_session_compact_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_session_compact_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_session_compact COMMAND app_drivers_session_compact_test)
    set_tests_properties(app_drivers_session_compact PROPERTIES LABELS unit TIMEOUT 60)
    add_executable(app_drivers_take_queue_test take_queue_test.cpp)
    target_link_libraries(app_drivers_take_queue_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_take_queue_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_take_queue COMMAND app_drivers_take_queue_test)
    set_tests_properties(app_drivers_take_queue PROPERTIES LABELS unit TIMEOUT 60)
    # The models a harness offers, by its account (model_catalog.cpp).
    add_executable(app_drivers_model_catalog_test model_catalog_test.cpp)
    target_link_libraries(app_drivers_model_catalog_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_model_catalog_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_model_catalog COMMAND app_drivers_model_catalog_test)
    set_tests_properties(app_drivers_model_catalog PROPERTIES LABELS unit TIMEOUT 60)

    # A Grok session's child batch in the session manager (grok_batches.cpp).
    add_executable(app_drivers_grok_batches_test grok_batches_test.cpp)
    target_link_libraries(app_drivers_grok_batches_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_grok_batches_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_grok_batches COMMAND app_drivers_grok_batches_test)
    set_tests_properties(app_drivers_grok_batches PROPERTIES LABELS unit TIMEOUT 60)

    # The person's /goal: what each harness is written, and a kept goal sent again (goal_command.cpp).
    add_executable(app_drivers_goal_command_test goal_command_test.cpp)
    target_link_libraries(app_drivers_goal_command_test PRIVATE nexus_app_drivers)
    target_compile_options(app_drivers_goal_command_test PRIVATE ${app_drivers_test_warnings})
    add_test(NAME app_drivers_goal_command COMMAND app_drivers_goal_command_test)
    set_tests_properties(app_drivers_goal_command PROPERTIES LABELS unit TIMEOUT 60)

    # Usage limits as in v1.0.80 (roadmap 2.8): one test per v1 case, those v2 does not meet yet marked with why.
    include(${CMAKE_CURRENT_SOURCE_DIR}/limits_credits.cmake)
endif()
