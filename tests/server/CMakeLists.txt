# Tests of nexus-server's driver supervisor (src/server/supervisor.h) and the AIs layer over it, with four labels:
#   unit           supervisor_test: the state machine by rule, every refusal and every deadline at its edges, text
#                  gathering and splitting, the failed-start count, shutdown from every phase; ais_unit: the
#                  drivers file; server_unit_home: the server's home and config (the settings files' own parsing is
#                  tests/window's config_unit); server_unit_pass: the
#                  order of a pass's end (flush, then release and state). Logic only: no processes,
#                  files, sockets or clock.
#   functional     ais_functional_*: the AIs layer's real processes (the fake driver, tests/driver, and shell
#                  scripts for drivers that start processes of their own) over real pipes, on a real store in a
#                  directory of the test's own, with short deadlines.
#   model          TLC: Supervisor.tla, its reversed witnesses, and the code's walks (supervisor_walk) checked against
#                  it. Needs TLA2TOOLS_JAR and java.
#   model_nightly  TLC: Supervisor.tla on its larger instance

set(warnings ${NEXUS_WARNINGS})

# The state cursor's walk (models/GreyCursorTrace.tla): the supervisor, what the window holds and how it draws it.
add_executable(grey_cursor_walk grey_cursor_walk.cpp)
target_link_libraries(grey_cursor_walk PRIVATE nexus_supervisor)
target_compile_options(grey_cursor_walk PRIVATE ${warnings})

# The out-of-credits walk (models/OutOfCreditsTrace.tla): the supervisor's credits, what reaches the transcript and
# the window's cursor over it.
add_executable(credits_walk credits_walk.cpp)
target_link_libraries(credits_walk PRIVATE nexus_supervisor)
target_compile_options(credits_walk PRIVATE ${warnings})

add_executable(supervisor_walk supervisor_walk.cpp)
target_link_libraries(supervisor_walk PRIVATE nexus_supervisor)
target_include_directories(supervisor_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(supervisor_walk PRIVATE ${warnings})
# The steering walk (tests/driver) goes with it: the nightly shard supervisor-rest builds supervisor_walk only.
add_dependencies(supervisor_walk steering_walk)
# The empty Enter's walk (models/TakeQueue.tla) goes with it, for the same shard.
add_executable(take_queue_walk take_queue_walk.cpp)
target_link_libraries(take_queue_walk PRIVATE nexus_supervisor)
target_include_directories(take_queue_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(take_queue_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk take_queue_walk)
include(goal_queue.cmake)
# The compaction bubble's walk (models/CompactionTrace.tla), for the same shard.
add_executable(compaction_walk compaction_walk.cpp)
target_link_libraries(compaction_walk PRIVATE nexus_supervisor)
target_include_directories(compaction_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(compaction_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk compaction_walk)
# Where a message taken into a running turn stands (models/SteerPlace.tla), for the same shard.
add_executable(steer_place_walk steer_place_walk.cpp)
target_link_libraries(steer_place_walk PRIVATE nexus_supervisor)
target_include_directories(steer_place_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(steer_place_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk steer_place_walk)
# Messages between AIs held, given and written in a turn by the hub and the recipient's supervisor (models/BusMail.tla).
add_executable(bus_mail_walk bus_mail_walk.cpp)
target_link_libraries(bus_mail_walk PRIVATE nexus_supervisor nexus_durable)
target_compile_options(bus_mail_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk bus_mail_walk)
# An AI's presence, held mail, declarations and return summary, by the hub and its supervisor (models/Ledger.tla).
add_executable(ledger_walk ledger_walk.cpp)
target_link_libraries(ledger_walk PRIVATE nexus_supervisor nexus_durable)
target_compile_options(ledger_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk ledger_walk)

add_executable(peer_talk_walk peer_talk_walk.cpp)
target_link_libraries(peer_talk_walk PRIVATE nexus_supervisor)
target_include_directories(peer_talk_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(peer_talk_walk PRIVATE ${warnings})
add_dependencies(supervisor_walk peer_talk_walk)

# The accounts out of credits kept across a start (src/server/credits_book.h): its text, its expiry and its file.
add_executable(credits_book_test credits_book_test.cpp)
target_link_libraries(credits_book_test PRIVATE nexus_supervisor)
target_compile_options(credits_book_test PRIVATE ${warnings})
add_test(NAME credits_book_unit COMMAND credits_book_test)
set_tests_properties(credits_book_unit PROPERTIES LABELS unit TIMEOUT 30)

# How a usage lookup ended and its server log line (src/server/usage_lookup.h): fake command results only.
add_executable(usage_lookup_test usage_lookup_test.cpp)
target_link_libraries(usage_lookup_test PRIVATE nexus_supervisor)
target_compile_options(usage_lookup_test PRIVATE ${warnings})
add_test(NAME server_unit_usage_lookup COMMAND usage_lookup_test)
set_tests_properties(server_unit_usage_lookup PROPERTIES LABELS unit TIMEOUT 30)
# The usage card, LOCKED (AGENTS.md "The usage card"): every case of tests/driver/usage_card_cases.json, for every
# harness, from what its code gives the server through the server's own parse, the hub and the shipped policy to the
# card's text. Its failure names the owner's rule. No process, no time, no socket.
add_executable(usage_card_test usage_card_test.cpp)
target_link_libraries(usage_card_test PRIVATE nexus_supervisor)
target_compile_options(usage_card_test PRIVATE ${warnings})
target_compile_definitions(usage_card_test PRIVATE NEXUS_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
add_test(NAME server_unit_usage_card_locked COMMAND usage_card_test)
set_tests_properties(server_unit_usage_card_locked PROPERTIES LABELS unit TIMEOUT 30)

add_executable(supervisor_test supervisor_test.cpp)
target_link_libraries(supervisor_test PRIVATE nexus_supervisor)
target_compile_options(supervisor_test PRIVATE ${warnings})

# The server's home and config, and the settings files' parsing (src/server/home.h, src/config.h).
add_executable(server_home_test home_test.cpp)
target_link_libraries(server_home_test PRIVATE nexus_supervisor)
target_compile_options(server_home_test PRIVATE ${warnings})
add_test(NAME server_unit_home COMMAND server_home_test)
set_tests_properties(server_unit_home PROPERTIES LABELS unit TIMEOUT 30)

# Driver errors in plain words (src/server/driver_messages.h): every error string of the drivers' sources and the
# server's own reports mapped to a message id, and each id worded by the shipped policy. Reads this checkout's files.
add_executable(driver_messages_test driver_messages_test.cpp)
target_link_libraries(driver_messages_test PRIVATE nexus_supervisor)
target_compile_definitions(driver_messages_test PRIVATE NEXUS_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_compile_options(driver_messages_test PRIVATE ${warnings})
add_test(NAME server_unit_driver_messages COMMAND driver_messages_test)
set_tests_properties(server_unit_driver_messages PROPERTIES LABELS unit TIMEOUT 30)

# nexus-receive (tools/nexus-receive): the path it answers is durable, file and directories synced. In a directory of
# the test's own; no server, no network.
if(NOT WIN32)
    add_test(NAME server_unit_receive COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/receive_test.py
             ${CMAKE_CURRENT_BINARY_DIR}/receive-work)
    set_tests_properties(server_unit_receive PROPERTIES LABELS unit TIMEOUT 30)
endif()

# One pass of the server's loop (src/server/pass.h): unit test and trace walk (models/LoopPass.tla).
add_executable(server_pass_test pass_test.cpp)
target_include_directories(server_pass_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_compile_options(server_pass_test PRIVATE ${warnings})
add_test(NAME server_unit_pass COMMAND server_pass_test)
set_tests_properties(server_unit_pass PROPERTIES LABELS unit TIMEOUT 30)

add_executable(pass_walk pass_walk.cpp)
target_link_libraries(pass_walk PRIVATE nexus_drivers nexus_durable)
target_include_directories(pass_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(pass_walk PRIVATE ${warnings})

# The restore of interrupted AIs (models/ResumeInterrupted.tla): Drivers, the supervisors, the hub and the store over
# an in-memory host, for ResumeInterruptedTrace.tla.
add_executable(resume_walk resume_walk.cpp)
target_link_libraries(resume_walk PRIVATE nexus_drivers nexus_durable)
target_include_directories(resume_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../sync)
target_compile_options(resume_walk PRIVATE ${warnings})

add_executable(driver_table_test driver_table_test.cpp)
target_link_libraries(driver_table_test PRIVATE nexus_supervisor)
target_compile_options(driver_table_test PRIVATE ${warnings})

add_executable(service_manifest_test service_manifest_test.cpp)
target_link_libraries(service_manifest_test PRIVATE nexus_services)
target_compile_options(service_manifest_test PRIVATE ${warnings})
add_test(NAME service_manifest_test COMMAND service_manifest_test)
set_tests_properties(service_manifest_test PROPERTIES LABELS unit TIMEOUT 30)

add_executable(service_process_functional service_process_functional.cpp)
target_link_libraries(service_process_functional PRIVATE nexus_services)
target_compile_options(service_process_functional PRIVATE ${warnings})
add_test(NAME service_process_functional COMMAND service_process_functional)
set_tests_properties(service_process_functional PROPERTIES LABELS functional TIMEOUT 30)
add_dependencies(model_checks service_process_functional)

# The AIs layer's real processes: POSIX, like nexus-server (not built natively on Windows, where nexus-server runs inside WSL2: CMakeLists.txt NEXUS_LINK).
if(NOT WIN32)
    find_package(Python3 3.9 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME service_manifest_projection COMMAND ${Python3_EXECUTABLE} -I
            ${CMAKE_CURRENT_SOURCE_DIR}/service_projection.py ${PROJECT_SOURCE_DIR}/tools/nexus-service-manifest)
        set_tests_properties(service_manifest_projection PROPERTIES LABELS functional TIMEOUT 30)
        add_test(NAME claude_auth_verified COMMAND ${Python3_EXECUTABLE} -I
                 ${CMAKE_CURRENT_SOURCE_DIR}/claude_auth_helper_test.py ${CMAKE_BINARY_DIR}/nexus-claude-auth)
        set_tests_properties(claude_auth_verified PROPERTIES LABELS functional TIMEOUT 120)
        add_test(NAME claude_auth_renewal COMMAND ${Python3_EXECUTABLE} -I
                 ${CMAKE_CURRENT_SOURCE_DIR}/claude_auth_renewal_test.py ${CMAKE_BINARY_DIR}/nexus-claude-auth)
        set_tests_properties(claude_auth_renewal PROPERTIES LABELS functional TIMEOUT 60)
        # The renewal's OAuth settings read, on made-up CLI files of both forms (source text, 2.1.339's string pool),
        # and its `settings` operation, which the driver's --check runs; its scratch directory is made in the build tree.
        add_test(NAME claude_auth_settings COMMAND ${Python3_EXECUTABLE} -I
                 ${CMAKE_CURRENT_SOURCE_DIR}/claude_auth_settings_test.py ${CMAKE_BINARY_DIR}/nexus-claude-auth
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(claude_auth_settings PROPERTIES LABELS functional TIMEOUT 60)
        if(NEXUS_LINK)
            add_test(NAME managed_services_functional COMMAND ${Python3_EXECUTABLE} -I
                ${CMAKE_CURRENT_SOURCE_DIR}/managed_services_functional.py ${NEXUS_SERVER_PROGRAM})
            set_tests_properties(managed_services_functional PROPERTIES LABELS functional TIMEOUT 45
                NEXUS_NEEDS nexus-server)
        endif()
    endif()

    add_executable(drivers_functional drivers_functional.cpp)
    target_link_libraries(drivers_functional PRIVATE nexus_drivers nexus_durable)
    target_compile_options(drivers_functional PRIVATE ${warnings})
    target_include_directories(drivers_functional PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_definitions(drivers_functional PRIVATE NEXUS_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    add_dependencies(drivers_functional nexus_fake_driver)
endif()

add_dependencies(model_checks grey_cursor_walk credits_walk supervisor_walk supervisor_test secrets_test signin_test server_pass_test pass_walk)
add_dependencies(model_checks resume_walk)

foreach(group start turns waiting waiting_unbounded bus_backlog coming_back protocol deadlines text failed_starts credential stop stop_hammered ai_removed
              hub_ai_removed queue take_queue take_queue_keeps_agents steer_place peer_talk shutdown restart continuation settings account place limit activity
              holds_work wake busy interrupted recover recover_says_why recover_keeps_host recover_limits recover_restart recover_ending_restart throttle_not_recovered account_verification_not_recovered red_clears_on_answer throttle_held system_prompts server_stops signin steering out_of_credits credits_held credits_progressed_by_call credits_at_start unreachable fable_only_limit
              credits_kept credits_switch account_switched credits_cursor stop_drops_wakes person_prompt_while_stopped stop_gives_back_the_persons_only
              blank_slate_drops_given_back_steers blank_slate_keeps_peer_messages_whole person_leads_after_stop blank_slate_ends_the_harness blank_slate_clears_the_goal person_prompt_while_stopped_with_goal_clear stale_build stale_kept compaction admin_start outside_signal)
    add_test(NAME supervisor_unit_${group} COMMAND supervisor_test ${group})
    set_tests_properties(supervisor_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
add_test(NAME ais_unit_driver_table COMMAND driver_table_test)
set_tests_properties(ais_unit_driver_table PROPERTIES LABELS unit TIMEOUT 30)
# The AI health check (src/server/ai_health.h, ai_readiness.h): its book, its checks before a start over fake files, the
# judgement of a driver's --check, the probes over a fake process host, and the readiness on the wire (unit); and each
# harness's fake driver started for real, with real files, and an AI added with every default (functional).
add_executable(ai_health_test ai_health_test.cpp)
target_link_libraries(ai_health_test PRIVATE nexus_ai_health nexus_sync)
target_compile_options(ai_health_test PRIVATE ${warnings})
add_test(NAME ais_unit_health COMMAND ai_health_test)
set_tests_properties(ais_unit_health PROPERTIES LABELS unit TIMEOUT 30)
# The policy's timers and limits (src/policy/limits.h): the shipped values, the refusals, a change read again on an injected
# clock reaching the readiness book and the sign-in desk (the supervisor's is the recover_limits group above).
add_executable(server_limits_test server_limits_test.cpp)
target_link_libraries(server_limits_test PRIVATE nexus_ai_health nexus_sync nexus_policy)
target_compile_options(server_limits_test PRIVATE ${warnings})
add_test(NAME policy_unit_server_limits COMMAND server_limits_test)
set_tests_properties(policy_unit_server_limits PROPERTIES LABELS unit TIMEOUT 30)

# The stall watch of a session's turn (src/server/turn_stall.h; rough edge re-f0f12c10): pure, the time an argument.
add_executable(turn_stall_test turn_stall_test.cpp)
target_link_libraries(turn_stall_test PRIVATE nexus_policy)
target_compile_options(turn_stall_test PRIVATE ${warnings})
add_test(NAME server_unit_turn_stall COMMAND turn_stall_test)
set_tests_properties(server_unit_turn_stall PROPERTIES LABELS unit TIMEOUT 30)

add_executable(ai_health_functional ai_health_functional.cpp)
target_link_libraries(ai_health_functional PRIVATE nexus_ai_health nexus_sync)
target_compile_options(ai_health_functional PRIVATE ${warnings})
add_test(NAME ais_functional_health COMMAND ai_health_functional)
set_tests_properties(ais_functional_health PROPERTIES LABELS functional TIMEOUT 60)
# Native peer messaging: which bus-send the server takes as the live session's (Supervisor::takesBusSend).
add_test(NAME supervisor_unit_bus_send COMMAND supervisor_test bus_send)
set_tests_properties(supervisor_unit_bus_send PROPERTIES LABELS unit TIMEOUT 30)
# Every group at once (supervisor_test with no group runs them all): a group left out of the lists above still runs
# (waiting_unbounded, busy and recover were never registered before 2026-11-30, found by the agents soak work).
add_test(NAME supervisor_unit_every_group COMMAND supervisor_test)
set_tests_properties(supervisor_unit_every_group PROPERTIES LABELS unit TIMEOUT 30)

# The secret dialog (docs/secrets.md): the desk, the prompt, their codecs, the hub over the server's store, the account's
# file at every crash point (all on MemFs: unit), and the leak test, which searches every output for the fake value.
# files_disk is functional: the file's and its directory's modes on the real filesystem, in a directory of its own.
# login_life is unit (a login's end, its notices, when a paste is asked for; time an argument); login_files is
# functional: a login file as it lies on the real filesystem (missing, a link, open to others, not one token, usable).
add_executable(secrets_test secrets_test.cpp)
target_link_libraries(secrets_test PRIVATE nexus_durable nexus_driver)
target_compile_options(secrets_test PRIVATE ${warnings})
target_include_directories(secrets_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
# The shared refusal cases (tests/policy/refusal_cases.json), which refusal_cases answers for the hub.
target_compile_definitions(secrets_test PRIVATE NEXUS_REFUSAL_CASES="${CMAKE_SOURCE_DIR}/tests/policy/refusal_cases.json")
foreach(group desk prompt codecs hub refusal_cases files files_crash leak leak_scan login_life)
    add_test(NAME secrets_unit_${group} COMMAND secrets_test ${group})
    set_tests_properties(secrets_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
if(NOT WIN32)
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/secrets_work)
    add_test(NAME secrets_functional_files_disk COMMAND secrets_test files_disk
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/secrets_work)
    set_tests_properties(secrets_functional_files_disk PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME secrets_functional_login_files COMMAND secrets_test login_files
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/secrets_work)
    set_tests_properties(secrets_functional_login_files PROPERTIES LABELS functional TIMEOUT 30)
endif()

# In-app sign-in (docs/secrets.md "Sign-in"): the URL and callback parsing, the desk, the window's opener, the one-shot
# gate's logic, the token scanner, the codecs, the hub over the server's store with the runner's hooks recorded, and the
# leak test over every output. All unit: no time, no sockets, no processes, no files (MemFs).
add_executable(signin_test signin_test.cpp)
target_link_libraries(signin_test PRIVATE nexus_durable)
target_compile_options(signin_test PRIVATE ${warnings})
target_include_directories(signin_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
foreach(group urls desk opener gate scanner codecs hub hub_switch hub_late hub_check_login hub_older hub_notice_once hub_own_email hub_restart_no_card hub_select_no_card leak leak_scan paste window_later)
    add_test(NAME signin_unit_${group} COMMAND signin_test ${group})
    set_tests_properties(signin_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
foreach(provider claude antigravity)
    tlc_test(tlc_window_later_${provider} WindowLaterTrace WindowLaterTrace.cfg pass
             SIMPLEWALK signin_test DATA WindowLaterTraceData SEED ${provider} STEPS 6)
endforeach()
tlc_test(tlc_window_later_early WindowLaterTrace WindowLaterTrace.cfg invariant PROPERTY WaitForClaim
         SIMPLEWALK signin_test DATA WindowLaterTraceData SEED claude STEPS 6 FAULTY early)

# Sign-in's processes for real, functional: the runner starting a FAKE `claude` (fake_claude.cpp: a made-up URL, a
# listener on loopback, a made-up token) under a pty, the helper, the window's gate on loopback, the replay; the test
# plays the browser. Each case in a directory of its own under the build tree. POSIX, as the runner is.
if(NOT WIN32)
    add_executable(nexus_fake_claude fake_claude.cpp)
    target_compile_options(nexus_fake_claude PRIVATE ${warnings})
    add_executable(signin_functional signin_functional.cpp)
    target_link_libraries(signin_functional PRIVATE nexus_signin_runner nexus_signin_gate)
    target_compile_options(signin_functional PRIVATE ${warnings})
    target_include_directories(signin_functional PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    add_dependencies(signin_functional nexus_fake_claude nexus-signin-open)
    foreach(case same_machine printed_url forwarded declined api_key stopped unguarded gate_in_use gate_v6_in_use late crashed
                 forwarded_v6 quick_exit group enrollment enrollment_failure account_spelling gate_cancel
                 claude_paste_page claude_no_paste_page device_page)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/signin-${case})
        add_test(NAME signin_functional_${case}
                 COMMAND signin_functional $<TARGET_FILE:nexus_fake_claude> ${NEXUS_SIGNIN_OPEN_PROGRAM} ${case}
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/signin-${case})
        set_tests_properties(signin_functional_${case} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()
endif()

if(NEXUS_LINK)
    # The server's test seams (src/server/test_seams.h): ignored by the shipped program's build of them, read by the
    # test build's (test_seams_test.cpp).
    add_executable(server_seams_shipped_test test_seams_test.cpp)
    target_link_libraries(server_seams_shipped_test PRIVATE nexus_test_seams_off)
    target_compile_options(server_seams_shipped_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME server_unit_seams_shipped COMMAND server_seams_shipped_test)
    set_tests_properties(server_unit_seams_shipped PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(server_seams_test_build_test test_seams_test.cpp ${CMAKE_SOURCE_DIR}/src/server/test_seams_on.cpp
        ${CMAKE_SOURCE_DIR}/src/server/flush_gate.cpp)
    target_compile_definitions(server_seams_test_build_test PRIVATE NEXUS_SEAMS_ON=1)
    target_include_directories(server_seams_test_build_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(server_seams_test_build_test PRIVATE nexus_store)
    target_compile_options(server_seams_test_build_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME server_unit_seams_test_build COMMAND server_seams_test_build_test)
    set_tests_properties(server_unit_seams_test_build PROPERTIES LABELS unit TIMEOUT 30)

    foreach(test bus_attachment_functional bus_listener_functional bus_grants_functional)
        add_executable(${test} ${test}.cpp)
        target_compile_options(${test} PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(${test} PRIVATE nexus_bus)
        add_test(NAME ${test} COMMAND ${test})
        set_tests_properties(${test} PROPERTIES LABELS functional TIMEOUT 30)
    endforeach()
    # The restart wait after a refused delivery (BusListeners::refusedRetryAfter): 1 s, doubling, capped; no real time.
    add_executable(bus_listener_backoff_test bus_listener_backoff_test.cpp)
    target_compile_options(bus_listener_backoff_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(bus_listener_backoff_test PRIVATE nexus_bus)
    add_test(NAME bus_listener_unit_backoff COMMAND bus_listener_backoff_test)
    set_tests_properties(bus_listener_unit_backoff PROPERTIES LABELS unit TIMEOUT 30)
    # A delivery's body staged as it arrives, never refused for its size (src/server/bus_frame.h,
    # models/BusBodyStaging.tla, docs/accounts.md "Message bus ownership"): the decoder's unit tests (bus_frame_test,
    # staging inside their working directory). Its spec, witnesses and walks are in tests/model. End to end:
    # bus_listener_functional's 33 MiB message.
    add_executable(bus_frame_test bus_frame_test.cpp)
    target_compile_options(bus_frame_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(bus_frame_test PRIVATE nexus_bus)
    foreach(group inline staged escapes large cut invalid nostaging)
        add_test(NAME bus_frame_unit_${group} COMMAND bus_frame_test ${group})
        set_tests_properties(bus_frame_unit_${group} PROPERTIES LABELS unit)
    endforeach()
    # Mail from the sprint (src/server/bus_sprint.h, models/BusSprintMail.tla, docs/accounts.md "Mail from the
    # sprint"): the unit tests (bus_sprint_test) run the desk in memory with a fake sprint helper. The spec on three
    # messages and a restart, its reversed witnesses (an unlisted sender shown, a nag shown, a deal shown before its take
    # ended, a failed take acknowledged with nothing shown), the code's walks (bus_sprint_walk) checked against it, and
    # its four faulty walks rejected. End to end: bus_chat_functional's sprint-mail scenario.
    add_executable(bus_sprint_test bus_sprint_test.cpp)
    target_compile_options(bus_sprint_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(bus_sprint_test PRIVATE nexus_bus)
    foreach(group admit sort takeref request taken desk rehook claimgate)
        add_test(NAME bus_sprint_unit_${group} COMMAND bus_sprint_test ${group})
        set_tests_properties(bus_sprint_unit_${group} PROPERTIES LABELS unit)
    endforeach()
    if(NOT WIN32)
        add_executable(bus_sprint_walk bus_sprint_walk.cpp)
        target_compile_options(bus_sprint_walk PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(bus_sprint_walk PRIVATE nexus_bus)
        add_dependencies(model_checks bus_sprint_walk)
        tlc_test(tlc_bus_sprint_spec BusSprintMail BusSprintMail.cfg pass)
        tlc_test(tlc_bus_sprint_witness_admit_other WBusSprintAdmitOther witnesses/WBusSprintAdmitOther.cfg invariant
                 PROPERTY OnlyRosterOrSprintShown)
        tlc_test(tlc_bus_sprint_witness_nag_turn WBusSprintNagTurn witnesses/WBusSprintNagTurn.cfg invariant
                 PROPERTY NagsNeverShownOrKept)
        tlc_test(tlc_bus_sprint_witness_show_early WBusSprintShowEarly witnesses/WBusSprintShowEarly.cfg invariant
                 PROPERTY DealShownAfterTake)
        tlc_test(tlc_bus_sprint_witness_drop_failed WBusSprintDropFailed witnesses/WBusSprintDropFailed.cfg invariant
                 PROPERTY AckedIsHandled)
        foreach(seed 1 2 3 4 5 6)
            tlc_test(tlc_bus_sprint_trace_seed_${seed} BusSprintMailTrace BusSprintMailTrace.cfg pass
                     SIMPLEWALK bus_sprint_walk DATA BusSprintMailTraceData SEED ${seed} STEPS 60)
        endforeach()
        foreach(fault nag-turn show-early admit-other drop-failed)
            tlc_test(tlc_bus_sprint_trace_faulty_${fault}_rejected BusSprintMailTrace BusSprintMailTrace.cfg deadlock
                     SIMPLEWALK bus_sprint_walk DATA BusSprintMailTraceData SEED 1 STEPS 20 FAULTY ${fault})
        endforeach()
    endif()
    if(Python3_Interpreter_FOUND)
        add_executable(bus_chat_probe bus_chat_probe.cpp)
        target_compile_options(bus_chat_probe PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(bus_chat_probe PRIVATE nexus_link)
        add_test(NAME bus_chat_functional COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/bus_chat_functional.py $<TARGET_FILE:nexus-server-seams>
            $<TARGET_FILE:nexus_fake_driver> $<TARGET_FILE:bus_chat_probe> ${NEXUS_SOCKET_TEMP})
        set_tests_properties(bus_chat_functional PROPERTIES LABELS functional TIMEOUT 60 NEXUS_NEEDS nexus-server)
        # /merge and /close all end to end (docs/merge.md): a real nexus-server, its store on disk, the fake harness and a
        # window linked as a window links (tests/server/merge_functional.py), each case in a directory of its own.
        add_executable(merge_probe merge_probe.cpp)
        target_compile_options(merge_probe PRIVATE ${NEXUS_WARNINGS})
        target_link_libraries(merge_probe PRIVATE nexus_link)
        foreach(case merge closeall restart failure clear archived)
            add_test(NAME merge_functional_${case} COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/merge_functional.py $<TARGET_FILE:nexus-server-seams>
                $<TARGET_FILE:nexus_fake_driver> $<TARGET_FILE:merge_probe> ${NEXUS_SOCKET_TEMP} ${case})
            set_tests_properties(merge_functional_${case} PROPERTIES LABELS functional TIMEOUT 90
                NEXUS_NEEDS nexus-server)
        endforeach()
        # Each tab's model and effort as another AI reads them (show sessions, who <name>), on the same server and window.
        add_test(NAME session_settings_functional COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/session_settings_functional.py $<TARGET_FILE:nexus-server-seams>
            $<TARGET_FILE:nexus_fake_driver> $<TARGET_FILE:merge_probe> ${NEXUS_SOCKET_TEMP})
        set_tests_properties(session_settings_functional PROPERTIES LABELS functional TIMEOUT 90
            NEXUS_NEEDS nexus-server)
        # The health check's look at an AI's directory held (src/server/ai_health.h Looks): the server serves all the same.
        add_test(NAME look_held_functional COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/look_held_functional.py $<TARGET_FILE:nexus-server-seams>
            $<TARGET_FILE:nexus_fake_driver> $<TARGET_FILE:merge_probe> ${NEXUS_SOCKET_TEMP})
        set_tests_properties(look_held_functional PROPERTIES LABELS functional TIMEOUT 90 NEXUS_NEEDS nexus-server)
        # /usage in an idle session whose Claude login's access token has ended (the server's own
        # helper, no network), and a Codex one's card in the window as its lookup ends.
        foreach(case refused renewed revoked interrupted joined drawn)
            add_test(NAME usage_idle_functional_${case} COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/usage_idle_functional.py $<TARGET_FILE:nexus-server-seams>
                $<TARGET_FILE:nexus_fake_driver> $<TARGET_FILE:merge_probe> ${NEXUS_SOCKET_TEMP} ${case})
            set_tests_properties(usage_idle_functional_${case} PROPERTIES LABELS functional TIMEOUT 60
                NEXUS_NEEDS nexus-server)
        endforeach()
    endif()
endif()

# Each case in a directory of its own under the build tree.
if(NOT WIN32)
    foreach(case normal stop silent turn_error turn_error_recovers exit_mid_turn malformed ignores_stop kill flood fails_first_start resume primary_route primary_admin restart
                 orphan escaped_output queue queue_unconfigured restart_unconfigured
                 stop_hammered stop_logged steer_into_turn steer_place account window unconfigured bus_admission bus_default_instance sign_in no_credential usage_limit out_of_credits continuation bus_continuation fable_switch_account fable_switch_model fable_auto_opus fable_reading_opus limit_unsupported no_account
                 usage_card_claude usage_card_claude_no_fable usage_card_codex usage_card_antigravity usage_card_grok
                 usage_card_muse usage_card_unknown
                 ai_removed ai_back_limited ai_removed_starting ai_back_before_stop
                 ai_back_limited_queue ai_back_moved ai_back_account no_registry no_registry_listed
                 instance_dir image_scope instance_elsewhere instance_moved
                 instance_default instance_removed held build_held secret_ask secret_sign_in secret_leak_witness closed
                 isolation)
        add_test(NAME ais_functional_${case} COMMAND drivers_functional $<TARGET_FILE:nexus_fake_driver>
                 ${CMAKE_CURRENT_BINARY_DIR}/ais-${case} ${case})
        set_tests_properties(ais_functional_${case} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()
endif()

# TLC (tlc_test is tests/model's): the spec on its small instance, every property.
# Per commit, each in a CI shard of its own (SHARD: capped at the shard's budget, 80 s). Alone on an idle 16-thread
# tlc host (amd-2, 2026-11-15), wall s / CPU s on eight workers and on four: plain 15.8/90 on eight; place 25.1/166 and
# 38.8/144; sign-in 16.2/100 and 29.7/108; switch 48.9/288 and 45.5/162. Switch does not get faster past four workers
# (the same 45-47 s on four CPUs as on sixteen), so it runs four and needs 44% less CPU, which is what a shard gets
# least of on a busy host; the others run eight, which nearly halves their time for 7-17% more CPU (in CI, no more
# than the runner's share of cores: tests/model/tlc-workers.cmake). Over 50 CI runs
# (pass p50/p90): plain 25/39 s, switch 46/64, place 42/55, sign-in 27/41; the timeouts were runs starved by other
# jobs on the host (sign-in generated 3,633 of its states in 55 s), not instances grown past their cap.
# Each is split (SPLIT): Settles, the one temporal property, is where the time goes (switch on four cores of a loaded
# host: every invariant and the 20 action properties 7.8 s, Settles alone 67.9 s, all together 122 s), and checked by
# halves it costs less than half (Settles of one prompt 38.7 s, of both 94.2 s). So <name>_temporal_1 and _2 check
# SettlesOdd and SettlesEven (Supervisor.tla: together, Settles) in shards of their own, and <name>_rest every
# invariant and the other properties, a few seconds each, in the supervisor-rest shard. Between them every property is
# checked for the same inputs and bounds. The slower Place and Switch temporal shards omit the write-only effects, sends and stops logs.
# Every guard, successor on the remaining fields, fair action and Settles observation is independent of those logs.
# The _rest shard checks safety with full histories, including NoSendOnOldAccount and ResumesItsAccount. Other
# instances retain full output in both halves (for example AI checks AbsentRunsNothing, which reads stops).
# The split checks run in the nightly's model-large job. Keep the plain safety check's heap independent of
# host RAM. On two workers, 512 MiB checked the same 97,575 states as 7 GiB at a fifth of the peak RSS.
# Leave the temporal checks and wider instances their own heap sizes.
tlc_test(tlc_supervisor MCSupervisor MCSupervisor.cfg pass WORKERS 8 NIGHTLY SPLIT Settles=SettlesOdd+SettlesEven)
set_property(TEST tlc_supervisor_rest APPEND PROPERTY ENVIRONMENT_MODIFICATION "JAVA_TOOL_OPTIONS=string_append: -Xmx512m")
tlc_test(tlc_supervisor_switch MCSupervisor MCSupervisorSwitch.cfg pass WORKERS 4 NIGHTLY
    SPLIT Settles=SettlesOdd+SettlesEven TEMPORALCFG SupervisorSettles.cfg)
tlc_test(tlc_supervisor_place MCSupervisor MCSupervisorPlace.cfg pass WORKERS 8 NIGHTLY
    SPLIT Settles=SettlesOdd+SettlesEven TEMPORALCFG SupervisorSettles.cfg)
tlc_test(tlc_supervisor_signin MCSupervisor MCSupervisorSignIn.cfg pass WORKERS 8 NIGHTLY
    SPLIT Settles=SettlesOdd+SettlesEven)
# An AI with fleet admin starting another AI's driver again (Supervisor.tla AdminStart; rough edge re-8ef092a8): its
# safety properties per commit, in the supervisor-rest shard (52,059 distinct states, 10 s on two workers), and its
# reversed witness: a start that passes a hold for a sign-in, and so would bring a sign-in card nobody but the person
# may bring.
tlc_test(tlc_supervisor_admin_start MCSupervisor MCSupervisorAdminStart.cfg pass)
tlc_test(tlc_supervisor_witness_admin_past_signin MCSupervisor witnesses/WSupAdminPastSignIn.cfg action
         PROPERTY AdminNeverPastSignIn)
# A turn shown stalled (Supervisor.tla StallWatch, StallTruthful, StallShown; src/server/turn_stall.h; rough edge
# re-f0f12c10, re-ad3be78a): per commit (108,094 distinct states; 36 s on the Studio), with its reversed witnesses: a
# detector that marks a quiet turn stalled on its silence alone, and the instance reaching a real stall (so
# StallTruthful is no vacuous truth).
tlc_test(tlc_supervisor_stall MCSupervisor MCSupervisorStall.cfg pass)
tlc_test(tlc_supervisor_witness_stall_without_messages MCSupervisor witnesses/WSupStallWithoutMessages.cfg invariant
         PROPERTY StallTruthful)
tlc_test(tlc_supervisor_witness_stall_reached MCSupervisor witnesses/WSupStallReached.cfg invariant
         PROPERTY NeverStalled)
# The held half (rough edge re-ad3be78a): the detector before it, silence alone, never shows a turn whose driver talks
# on while its harness takes in nothing delivered into it (StallShown); and a held stall is reached at all.
tlc_test(tlc_supervisor_witness_stall_ignores_held MCSupervisor witnesses/WSupStallIgnoresHeld.cfg invariant
         PROPERTY StallShown)
tlc_test(tlc_supervisor_witness_stall_held_reached MCSupervisor witnesses/WSupStallHeldReached.cfg invariant
         PROPERTY NeverStalledHeld)
# The limit's per-commit instance runs in the supervisor-rest shard on two workers, like the witnesses beside it:
# 4,497 states, 4 s on an idle machine, so the 60 s cap leaves fifteen times that for a loaded runner. Its two-prompt
# instance (69 s on two workers) and the wide one run nightly.
tlc_test(tlc_supervisor_limit MCSupervisor MCSupervisorLimit.cfg pass NIGHTLY)
tlc_test(tlc_supervisor_limit_two MCSupervisor MCSupervisorLimitTwo.cfg pass WORKERS 8 NIGHTLY CAP 900)
tlc_test(tlc_supervisor_limit_wide MCSupervisor MCSupervisorLimitWide.cfg pass WORKERS 8 NIGHTLY CAP 900)
# The limit with the AI taken out of ais.json and put back (MCSupervisorLimitAI.cfg: 15,450 states, 40 s on
# two workers), nightly; per commit, the walk's limit changes meet its removals in tlc_supervisor_trace_ais_*.
tlc_test(tlc_supervisor_limit_ai MCSupervisor MCSupervisorLimitAI.cfg pass WORKERS 8 NIGHTLY CAP 900)
# The AI taken out of ais.json and put back, with no server restart (MCSupervisorAI.cfg, 32,163 distinct states), and
# with no AIs list held (a start whose committed files do not read), then the first list applied
# (MCSupervisorAIUnknown.cfg, 14,803 distinct states): their invariants and action properties per commit
# (tlc_supervisor_ai_rest in a CI shard of its own, tlc_supervisor_ai_unknown), their liveness (AILive: Settles and
# AbsentEnds) nightly (tlc_supervisor_ai_temporal_1 and _2, each in a nightly shard of its own, and
# tlc_supervisor_ai_unknown_live). TLC's liveness check evaluates the fair actions (Timeout, ExitKilled) on every
# edge, and #427 widened them: with no state more, the liveness took MCSupervisorAIUnknown from 72 s to 117 s on one
# worker of a bench (AbsentEnds alone 49 s to 122 s, Settles 40 s to 83 s; its invariants 5 s either way) and
# MCSupervisorAI from 3 min 31 s to 5 min 54 s, past the per-commit caps. MCSupervisor.tla defines AILive.
tlc_test(tlc_supervisor_ai MCSupervisor MCSupervisorAI.cfg pass WORKERS 8 NIGHTLY
    SPLIT AILive=SettlesOdd+SettlesEvenAbsentEnds)
tlc_test(tlc_supervisor_ai_unknown MCSupervisor MCSupervisorAIUnknown.cfg pass WORKERS 8 SPLITMODE rest:AILive NIGHTLY)
tlc_test(tlc_supervisor_ai_unknown_live MCSupervisor MCSupervisorAIUnknown.cfg pass WORKERS 8 NIGHTLY
    SPLITMODE as:AILive=AILive)
# Nightly with a restart while the AI is out as well (MCSupervisorAIRestart.cfg, 65,189 states, 62 s on eight workers
# on an M-series Mac, most of it the liveness check). The walk's restarts while the AI is out are checked per commit
# (tlc_supervisor_trace_ais_*).
tlc_test(tlc_supervisor_ai_restart MCSupervisor MCSupervisorAIRestart.cfg pass WORKERS 8 NIGHTLY CAP 900)
tlc_test(tlc_supervisor_queue MCSupervisor MCSupervisorQueue.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_wide MCSupervisor MCSupervisorWide.cfg pass WORKERS 8 NIGHTLY CAP 900)
tlc_test(tlc_supervisor_switch_wide MCSupervisor MCSupervisorSwitchWide.cfg pass WORKERS 8 NIGHTLY CAP 900)
tlc_test(tlc_supervisor_place_wide MCSupervisor MCSupervisorPlaceWide.cfg pass WORKERS 8 NIGHTLY CAP 900)

# Reversed witnesses: each broken variant must be rejected by the property named.
tlc_test(tlc_supervisor_witness_resend_after_cut WSupResendAfterCut WSupResendAfterCut.cfg invariant PROPERTY AtMostOnce)
tlc_test(tlc_supervisor_witness_turn_reuse     WSupTurnReuse     WSupTurnReuse.cfg     invariant PROPERTY TurnsIncrease)
tlc_test(tlc_supervisor_witness_stale_text     WSupStaleText     WSupStaleText.cfg     action    PROPERTY EffectsForOpen)
tlc_test(tlc_supervisor_witness_two_drivers    WSupTwoDrivers    WSupTwoDrivers.cfg    invariant PROPERTY OneDriver)
tlc_test(tlc_supervisor_witness_no_cut_on_exit WSupNoCutOnExit   WSupNoCutOnExit.cfg   invariant PROPERTY OneTurn)
tlc_test(tlc_supervisor_witness_start_loop     WSupStartLoop     WSupStartLoop.cfg     invariant PROPERTY LimitHolds)
tlc_test(tlc_supervisor_witness_no_stop_timeout WSupNoStopTimeout WSupNoStopTimeout.cfg liveness PROPERTY Settles)
tlc_test(tlc_supervisor_witness_send_while_open WSupSendWhileOpen WSupSendWhileOpen.cfg invariant PROPERTY OneTurn)
tlc_test(tlc_supervisor_witness_write_before_flush WSupWriteBeforeFlush WSupWriteBeforeFlush.cfg invariant
    PROPERTY AtMostOnce)
tlc_test(tlc_supervisor_witness_text_lost      WSupTextLost      WSupTextLost.cfg      action    PROPERTY TextKept)
tlc_test(tlc_supervisor_witness_start_fresh    WSupStartFresh    WSupStartFresh.cfg    action    PROPERTY StartsSound)
tlc_test(tlc_supervisor_witness_send_no_credential WSupSendNoCredential WSupSendNoCredential.cfg action
         PROPERTY NoSendWithoutCredential)
tlc_test(tlc_supervisor_witness_take_while_open WSupTakeWhileOpen WSupTakeWhileOpen.cfg action PROPERTY TakesAtTurnEnd)
tlc_test(tlc_supervisor_witness_take_newest    WSupTakeNewest    WSupTakeNewest.cfg    action    PROPERTY TakesAtTurnEnd)
tlc_test(tlc_supervisor_witness_take_keeps     WSupTakeKeeps     WSupTakeKeeps.cfg     invariant PROPERTY QueueSound)
tlc_test(tlc_supervisor_witness_stop_again     WSupStopAgain     WSupStopAgain.cfg     invariant PROPERTY StopOnce)
tlc_test(tlc_supervisor_witness_stop_start_ignored WSupStopStartIgnored WSupStopStartIgnored.cfg action
         PROPERTY StopEndsWhatRuns)
tlc_test(tlc_supervisor_witness_stop_latched   WSupStopLatched   WSupStopLatched.cfg   action    PROPERTY NoLatchedStop)
tlc_test(tlc_supervisor_witness_setting_mid_turn WSupSettingMidTurn WSupSettingMidTurn.cfg action
         PROPERTY SettingLeavesTurn)
tlc_test(tlc_supervisor_witness_setting_ignored WSupSettingIgnored WSupSettingIgnored.cfg action
         PROPERTY WrittenWithSetting)
tlc_test(tlc_supervisor_witness_setting_not_cleared WSupSettingNotCleared WSupSettingNotCleared.cfg action
         PROPERTY WrittenWithSetting)
tlc_test(tlc_supervisor_witness_starts_on_defaults WSupStartsOnDefaults WSupStartsOnDefaults.cfg action
         PROPERTY StartsOnSetting)
tlc_test(tlc_supervisor_witness_account_ignored WSupAccountIgnored WSupAccountIgnored.cfg action
         PROPERTY NoSendOnOldAccount)
tlc_test(tlc_supervisor_witness_account_cuts WSupAccountCuts WSupAccountCuts.cfg action PROPERTY AccountKeepsTurn)
tlc_test(tlc_supervisor_witness_place_ignored WSupPlaceIgnored WSupPlaceIgnored.cfg action PROPERTY NoSendInOldPlace)
tlc_test(tlc_supervisor_witness_resume_elsewhere WSupResumeElsewhere WSupResumeElsewhere.cfg action
         PROPERTY ResumesItsDir)
tlc_test(tlc_supervisor_witness_resume_other_account WSupResumeElsewhere WSupResumeOtherAccount.cfg action
         PROPERTY ResumesItsAccount)
tlc_test(tlc_supervisor_witness_summary_lost WSupSummaryLost WSupSummaryLost.cfg action PROPERTY SummaryOwed)
# The limit: a driver started without it is never kept for a limited session, and tightening stops an open turn.
tlc_test(tlc_supervisor_witness_limit_not_retired WSupLimitNotRetired WSupLimitNotRetired.cfg invariant
         PROPERTY NeverWeaker)
tlc_test(tlc_supervisor_witness_limit_no_stop WSupLimitNoStop WSupLimitNoStop.cfg invariant PROPERTY NeverWeaker)
# The server's stop under a tightened limit that writes nothing to tell the AI to go on (the code before 2026-11-30).
tlc_test(tlc_supervisor_witness_limit_stop_untold WSupLimitStopUntold WSupLimitStopUntold.cfg action
         PROPERTY ServerStopTold)
tlc_test(tlc_supervisor_witness_adopt_keeps_weaker WSupAdoptKeepsWeaker WSupAdoptKeepsWeaker.cfg invariant
         PROPERTY NeverWeaker)
# The state cursor's activity (ActivityOf): idle while a prompt waits, a crash shown as idle, and down that turns idle
# when its driver is collected.
tlc_test(tlc_supervisor_witness_idle_while_waiting WSupIdleWhileWaiting WSupIdleWhileWaiting.cfg invariant
         PROPERTY BrokenIdleWaitsForPerson)
tlc_test(tlc_supervisor_witness_crash_idle WSupCrashIdle WSupCrashIdle.cfg action PROPERTY BrokenCrashShowsDown)
tlc_test(tlc_supervisor_witness_down_forgotten WSupDownForgotten WSupDownForgotten.cfg action
         PROPERTY BrokenDownLeavesByWork)
# An AI with no driver configured shown idle.
tlc_test(tlc_supervisor_witness_no_driver_idle WSupNoDriverIdle WSupNoDriverIdle.cfg invariant
         PROPERTY BrokenNoDriverShowsDown)
# The AI taken out of ais.json: a removal that leaves the turn running, and a take while it is out.
tlc_test(tlc_supervisor_witness_remove_leaves_turn WSupRemoveLeavesTurn WSupRemoveLeavesTurn.cfg invariant
         PROPERTY AbsentRunsNothing)
tlc_test(tlc_supervisor_witness_take_while_absent WSupTakeWhileAbsent WSupTakeWhileAbsent.cfg action
         PROPERTY AbsentKeepsPrompts)
# A start holding no AIs list that reads the AI as in it.
tlc_test(tlc_supervisor_witness_unknown_listed WSupUnknownListed WSupUnknownListed.cfg action PROPERTY NoSendUnknown)

# A session that breaks while the server runs recovers by itself, red only after repeats within a window
# (Supervisor.tla Recover, ForgetRecoveries; MCSupervisorRecoverOne.cfg, and MCSupervisorRecoverTwo.cfg nightly with
# no cap: it is large), and its reversed witness: a session that stays broken.
tlc_test(tlc_supervisor_recover MCSupervisor MCSupervisorRecoverOne.cfg pass WORKERS 8 CAP 900)
tlc_test(tlc_supervisor_recover_two MCSupervisor MCSupervisorRecoverTwo.cfg pass WORKERS 8 NIGHTLY CAP 0)
tlc_test(tlc_supervisor_witness_broken_stays WSupBrokenStays WSupBrokenStays.cfg invariant
         PROPERTY RedOnlyAfterRepeats)
# A broken session shows red at once, never busy while its recovery is owed (Supervisor.tla BrokenNeverBusy; Glenn,
# 2026-11-29: "if the session is broken, just make the cursor red. the end."), and its reversed witness: a recovery
# owed shown busy, as the code from #231 to 2026-12-04.
tlc_test(tlc_supervisor_witness_owed_busy WSupOwedBusy WSupOwedBusy.cfg invariant PROPERTY BrokenNeverBusy)
# A recovery owed for work kept across a stop or a crash of the server (Supervisor.tla OwedWork, OwedWorkSurvives), and
# its reversed witness: a mark of the open turn alone, which drops the recovery.
tlc_test(tlc_supervisor_witness_owed_work_lost WSupOwedWorkLost WSupOwedWorkLost.cfg action
         PROPERTY OwedWorkSurvives)
# A turn's rate limit or overload owes no recovery: nexus retries nothing on top of the harness (Supervisor.tla
# NoRecoveryForThrottle), and its reversed witness: the code before 2026-11-30, which recovered it.
tlc_test(tlc_supervisor_witness_throttle_recovers WSupThrottleRecovers WSupThrottleRecovers.cfg action
         PROPERTY NoRecoveryForThrottle)
# A system prompt (the server's "please continue", as a wake) never shows as the person's entry (Supervisor.tla
# NoSystemPromptAsPerson; Glenn, 2026-11-30), and its reversed witness: the code before, which showed it.
tlc_test(tlc_supervisor_witness_resume_as_person WSupResumeAsPerson WSupResumeAsPerson.cfg invariant
         PROPERTY NoSystemPromptAsPerson)
# The person's switch of account tells the AI to go on, once, only with nothing running or waiting (Supervisor.tla
# Switched, SwitchContinues; Glenn, 2026-12-04: "I would like you to push an implicit [Please continue] after I switch
# to a new account"), and its reversed witnesses: the code before, which told nothing, and a switch that tells it into
# an open turn or past what waits.
tlc_test(tlc_supervisor_witness_switch_untold WSupSwitchUntold WSupSwitchUntold.cfg action PROPERTY SwitchContinues)
tlc_test(tlc_supervisor_witness_switch_into_turn WSupSwitchIntoTurn WSupSwitchIntoTurn.cfg action
         PROPERTY SwitchContinues)

# A driver adopted from an older build by a swap is retired at its next idle point, never cutting work, and always in
# the end unless child agents or its harness's own work run on, its harness does not report all its work, or its AI is
# held (Supervisor.tla Adopt, RetireStale, StaleRetireNeverCutsWork, StaleEventuallyFresh; MCSupervisorStale.cfg, a
# harness that reports all its work: 5,275 distinct states, 21 s on four workers of the macbook, most of it the
# liveness check; MCSupervisorStaleHidden.cfg, both kinds of harness, the safety properties:
# 10,223, 4 s; MCSupervisorStaleHold.cfg, the hold set and lifted, without the agent reports: 2,615, 10 s), and its
# reversed witnesses: a retirement that cuts the turn or the agents it finds; one that trusts a harness that does not
# report all its work, and cuts what it hides (WSupStaleHiddenCut); and the code before, which never retired one. The
# three instances run in the nightly (.github/model-shards.txt); the witnesses and traces every pull request.
tlc_test(tlc_supervisor_stale MCSupervisor MCSupervisorStale.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_stale_hidden MCSupervisor MCSupervisorStaleHidden.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_stale_hold MCSupervisor MCSupervisorStaleHold.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_witness_stale_hidden_cut WSupStaleHiddenCut WSupStaleHiddenCut.cfg invariant
         PROPERTY StaleRetireNeverCutsWork)
tlc_test(tlc_supervisor_witness_stale_cuts_turn WSupStaleCutsTurn WSupStaleCutsTurn.cfg invariant
         PROPERTY StaleRetireNeverCutsWork)
tlc_test(tlc_supervisor_witness_stale_never_retired WSupStaleNeverRetired WSupStaleNeverRetired.cfg liveness
         PROPERTY StaleEventuallyFresh)

# The driver's reports of child agents and the harness's own work (Supervisor.tla AgentReports: the activity they show,
# the working mark they keep, a stop with no turn open that ends them), with recoveries on nightly (a recovery's prompt
# and then a crash while they keep the mark: OneResumeAtATime); usage and model limits that hand the work on as a
# continuation (LimitReports); and their reversed witnesses: a stop with nothing running, a mark that forgets the
# agents, a continuation written twice.
tlc_test(tlc_supervisor_agents MCSupervisor MCSupervisorAgents.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_agents_recover MCSupervisor MCSupervisorAgentsRecover.cfg pass WORKERS 8 NIGHTLY CAP 0)
tlc_test(tlc_supervisor_limits MCSupervisor MCSupervisorLimits.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_limits_wide MCSupervisor MCSupervisorLimitsWide.cfg pass WORKERS 8 NIGHTLY CAP 0)
tlc_test(tlc_supervisor_witness_stop_idle_anyway WSupStopIdleAnyway WSupStopIdleAnyway.cfg action
         PROPERTY AgentStopForLast)
tlc_test(tlc_supervisor_witness_agents_forgotten WSupAgentsForgotten WSupAgentsForgotten.cfg action
         PROPERTY AgentsSurviveStop)
tlc_test(tlc_supervisor_witness_continue_twice WSupContinueTwice WSupContinueTwice.cfg invariant PROPERTY AtMostOnce)

# An AI working when the server stopped is told to go on, once per stop, and an idle one never
# (models/ResumeInterrupted.tla, with the background agents and two sessions), and its reversed witnesses: a mark of
# the turn alone, a restore that keeps the mark, a driver's own exit that tells, a stop that clears the mark.
tlc_test(tlc_resume_interrupted ResumeInterrupted ResumeInterrupted.cfg pass)
# What became of a driver's background work, told once across restarts and never guessed (models/EndedWork.tla), and
# its reversed witnesses: the facts in memory only, a confirmation that does not clear them, a restore that says
# "ended", and the send's commit taken as its delivery.
tlc_test(tlc_ended_work EndedWork EndedWork.cfg pass)
tlc_test(tlc_ended_work_witness_in_memory WEndedWorkInMemory WEndedWorkInMemory.cfg invariant PROPERTY SeenOnce)
tlc_test(tlc_ended_work_witness_twice WEndedWorkTwice WEndedWorkTwice.cfg invariant PROPERTY SeenOnce)
tlc_test(tlc_ended_work_witness_guessed WEndedWorkGuessed WEndedWorkGuessed.cfg invariant PROPERTY UnseenOnce)
tlc_test(tlc_ended_work_witness_one_step WEndedWorkOneStep WEndedWorkOneStep.cfg invariant
         PROPERTY ClearedWasReceived)
tlc_test(tlc_ended_work_witness_later_in_memory WEndedWorkLaterInMemory WEndedWorkLaterInMemory.cfg invariant
         PROPERTY UpdatesKept)
tlc_test(tlc_ended_work_witness_release_unsaid WEndedWorkReleaseUnsaid WEndedWorkReleaseUnsaid.cfg invariant
         PROPERTY ClearedWasReceived)
tlc_test(tlc_resume_interrupted_witness_turn_only WResumeTurnOnly WResumeTurnOnly.cfg invariant PROPERTY Debt)
tlc_test(tlc_resume_interrupted_witness_keeps_mark WResumeKeepsMark WResumeKeepsMark.cfg invariant PROPERTY Debt)
tlc_test(tlc_resume_interrupted_witness_driver_exit WResumeOnDriverExit WResumeOnDriverExit.cfg invariant
         PROPERTY NeverIdleTold)
tlc_test(tlc_resume_interrupted_witness_stop_clears WResumeStopClears WResumeStopClears.cfg invariant PROPERTY Debt)
# The server's own stops (Glenn, 2026-11-30: "We aim not to interrupt AIs, and when we do, ask them to please
# continue."): a reload stops a turn only to keep the limit, that turn is told to go on, with nobody's nudge (Resumed,
# under LiveSpec), and the person's stop never is; and their reversed witnesses: the server's stop telling nothing (the
# code before), the person's stop told to go on, a reload that stops a turn for any change of the limit.
tlc_test(tlc_resume_interrupted_live ResumeInterrupted ResumeInterruptedLive.cfg pass)
tlc_test(tlc_resume_interrupted_witness_server_stop_untold WResumeServerStopUntold WResumeServerStopUntold.cfg invariant
         PROPERTY ServerStopResumed)
tlc_test(tlc_resume_interrupted_witness_person_stop_told WResumePersonStopTold WResumePersonStopTold.cfg invariant
         PROPERTY PersonStopNotResumed)
tlc_test(tlc_resume_interrupted_witness_reload_stops_turn WReloadStopsTurn WReloadStopsTurn.cfg action
         PROPERTY ReloadStopsOnlyWeaker)
# Bound to the code: the server's walks (resume_walk: Drivers' restore, the supervisors' mark and recovery, the hub and
# the store, with clean stops, crashes, a crash between two sessions' restores, background agents with no turn open,
# a driver's own exit, a reload), each a behaviour of the spec; a stop that clears the mark, and a restore that keeps
# it, rejected.
foreach(seed 1 2 3)
    tlc_test(tlc_resume_interrupted_trace_seed_${seed} ResumeInterruptedTrace ResumeInterruptedTrace.cfg pass
             SIMPLEWALK resume_walk DATA ResumeInterruptedTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault stop-clears keep-mark untold)
    string(REPLACE "-" "_" name "${fault}")
    tlc_test(tlc_resume_interrupted_trace_faulty_${name}_rejected ResumeInterruptedTrace ResumeInterruptedTrace.cfg
             deadlock SIMPLEWALK resume_walk DATA ResumeInterruptedTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

# Trace binding: the supervisor's random walks, each a behaviour of Supervisor.tla.
foreach(seed 1 2 3 4 12)
    tlc_test(tlc_supervisor_trace_seed_${seed} SupervisorTrace SupervisorTrace.cfg pass SUPWALK SEED ${seed} STEPS 600)
endforeach()
# With the AI taken out of ais.json and put back among the other steps. Seed 15 restarts holding no AIs list, then
# applies one without the AI in it; seed 19 applies lists without it, with it, and without it again (seeds as the walk
# draws since the recovery's steps joined it, 2026-11-30).
foreach(seed 13 14 15 19)
    tlc_test(tlc_supervisor_trace_ais_seed_${seed} SupervisorTrace SupervisorTrace.cfg pass SUPWALK CHURN
             SEED ${seed} STEPS 600)
endforeach()

# With the driver's reports among the steps: child agents and the harness's own work (activity, the working mark they
# keep, a stop with no turn open that ends them), and usage and model limits that hand the work on as a continuation.
# Seed 3 stops agents with no turn open and sends a continuation; 12 and 13 send continuations; 27 recovers a turn's
# error on an idle driver that counts agents, so the go-on prompt is written to it, never ending it (KeepsWork).
foreach(seed 3 12 13 27)
    tlc_test(tlc_supervisor_trace_reports_seed_${seed} SupervisorTrace SupervisorTrace.cfg pass SUPWALK REPORTS
             SEED ${seed} STEPS 1000)
endforeach()
# With swaps among the steps: the driver adopted alive, its harness reporting all its work or not and its AI held or
# not, the hold flipped while stale, then retired at its idle point (AdoptWith, SetHoldWith, RetireStale). Seeds 1, 8
# and 12 retire one, one and two stale drivers, keep drivers of a harness that does not report across later swaps, and
# flip the hold; reports seed 26 retires one with agents and the harness's work about. (Seeds 5 and reports 6 retired
# none once a switch of account told the AI to go on, which changed their walks.)
foreach(seed 1 8 12)
    tlc_test(tlc_supervisor_trace_swaps_seed_${seed} SupervisorTrace SupervisorTrace.cfg pass SUPWALK SWAPS
             SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_supervisor_trace_swaps_reports_seed_26 SupervisorTrace SupervisorTrace.cfg pass SUPWALK SWAPS REPORTS
         SEED 26 STEPS 1000)
# With the harness's compactions among the steps (Supervisor.tla CompactionReports): a start, an end ok or failed, in a
# turn or between turns; an ok end appends its one entry ("C") after the text gathered so far. Their own rules are
# models/Compaction.tla's (tlc_compaction_*); here the supervisor's whole trace still matches with them in it, reports too.
foreach(seed 1 2 3)
    tlc_test(tlc_supervisor_trace_compactions_seed_${seed} SupervisorTrace SupervisorTrace.cfg pass SUPWALK COMPACTIONS
             SEED ${seed} STEPS 1000)
endforeach()
tlc_test(tlc_supervisor_trace_compactions_reports_seed_4 SupervisorTrace SupervisorTrace.cfg pass SUPWALK COMPACTIONS
         REPORTS SEED 4 STEPS 1000)
# A restart that loses the continuation must be rejected (seed 12 restarts with one owed).
tlc_test(tlc_supervisor_trace_faulty_continue_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK REPORTS SEED 12 STEPS 1000 FAULTY continue)

# The binding can fail: a restart that loses the next turn number, the session id, the queue, the model and effort, the
# account or the harness session's directory must be rejected. The queue's seed is one whose walk restarts with
# prompts queued.
foreach(fault turn resume)
    tlc_test(tlc_supervisor_trace_faulty_${fault}_rejected SupervisorTrace SupervisorTrace.cfg invariant
             PROPERTY TraceMatches SUPWALK SEED 1 STEPS 600 FAULTY ${fault})
endforeach()
# The setting's seed is one whose walk sets a model or effort before a restart.
tlc_test(tlc_supervisor_trace_faulty_setting_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 1 STEPS 600 FAULTY setting)
tlc_test(tlc_supervisor_trace_faulty_queue_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 12 STEPS 600 FAULTY queue)
# The account's seed is one whose walk sets an account before a restart.
tlc_test(tlc_supervisor_trace_faulty_account_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 2 STEPS 600 FAULTY account)
# The directory's seed is one whose walk restarts with a harness session made in another directory than the session's.
tlc_test(tlc_supervisor_trace_faulty_dir_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 2 STEPS 600 FAULTY dir)
# The limit's seed is one whose walk restarts while the session is limited.
tlc_test(tlc_supervisor_trace_faulty_limit_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 1 STEPS 600 FAULTY limit)
# The code's activity (the window's state cursor) is bound too: a walk whose recorded activity reads a crash as idle is
# rejected.
tlc_test(tlc_supervisor_trace_faulty_activity_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 1 STEPS 600 FAULTY activity)
# A restart that loses the working mark, and so does not tell an AI the stop interrupted to go on, is rejected. Seed 2's
# walk restarts three times after a stop that cut a turn.
tlc_test(tlc_supervisor_trace_faulty_interrupt_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 2 STEPS 600 FAULTY interrupt)
# A server whose supervisor is never told the AI was taken out of ais.json is rejected.
tlc_test(tlc_supervisor_trace_faulty_remove_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK CHURN SEED 13 STEPS 600 FAULTY remove)
# A restart holding no AIs list that starts the supervisor with its AI in it is rejected.
tlc_test(tlc_supervisor_trace_faulty_unknown_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK CHURN SEED 15 STEPS 600 FAULTY unknown)
# A supervisor that runs no recovery (a broken session stays broken) must be rejected: the model owes one.
tlc_test(tlc_supervisor_trace_faulty_recover_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK SEED 1 STEPS 600 FAULTY recover)
# A switch of account that tells the AI nothing (the code before 2026-12-04) must be rejected: the model writes the
# server's prompt to go on. Churn seed 15's walk switches the account once with nothing running or waiting (seeds 19
# and reports 3, 12 and 13 tell it in the walks above).
tlc_test(tlc_supervisor_trace_faulty_switch_rejected SupervisorTrace SupervisorTrace.cfg invariant
         PROPERTY TraceMatches SUPWALK CHURN SEED 15 STEPS 600 FAULTY switch)

# An empty Enter with prompts queued (models/TakeQueue.tla): the spec on six prompts, two driver exits and a child agent
# at a time, with drivers that steer and drivers that do not, every property; a reversed witness each for an Enter that
# drops the queue, one that opens the joined turn before the stopped turn's done (two turns open), a take after it that
# takes one prompt, not the queue, and an Enter that stops the turn whatever runs (the code of PRs #227 and #228, which
# ended Rowan's child agents: KeepsAgents); the code's walks (take_queue_walk: the supervisor and the shipped server
# policy) checked against the spec, and a walk that reads the Enter as a plain stop rejected (a step the spec cannot
# take), and one that also stops the turn it leaves running rejected by KeepsAgents itself.
tlc_test(tlc_take_queue TakeQueue TakeQueue.cfg pass NIGHTLY)
foreach(witness Drop:invariant:QueuedOnceInOrder NoStop:invariant:OneTurn Single:action:JoinTakesAll
                StopAgents:invariant:KeepsAgents)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 expect)
    list(GET parts 2 property)
    string(TOLOWER "${fault}" lower)
    tlc_test(tlc_take_queue_witness_${lower} TakeQueue witnesses/WTakeQueue${fault}.cfg ${expect} PROPERTY ${property})
endforeach()
foreach(seed 1 2 3 4 5)
    tlc_test(tlc_take_queue_trace_seed_${seed} TakeQueueTrace TakeQueueTrace.cfg pass SIMPLEWALK take_queue_walk
             DATA TakeQueueTraceData SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_take_queue_trace_faulty_stop_rejected TakeQueueTrace TakeQueueTrace.cfg deadlock
         SIMPLEWALK take_queue_walk DATA TakeQueueTraceData SEED 1 STEPS 600 FAULTY stop)
tlc_test(tlc_take_queue_trace_faulty_stop_agents_rejected TakeQueueTrace TakeQueueTrace.cfg invariant
         PROPERTY KeepsAgents SIMPLEWALK take_queue_walk DATA TakeQueueTraceData SEED 1 STEPS 600 FAULTY stop-agents)

# Where a message taken into a running turn stands (models/SteerPlace.tla; Glenn, 2026-11-30: "Ignore the CLA should
# have been below all that."): the spec on five pieces of text, three messages taken in and two turns, every invariant;
# the reversed witness of the code before it (the message's entry stored while the AI's block stays open: Placed); the
# supervisor's walks (steer_place_walk) checked against the spec, and a walk that keeps the old order rejected.
tlc_test(tlc_steer_place SteerPlace SteerPlace.cfg pass NIGHTLY)
tlc_test(tlc_steer_place_witness_noflush SteerPlace witnesses/WSteerPlaceNoFlush.cfg invariant PROPERTY Placed)
# The reversed witness of a cut that never marks the text after it as going on its block (the window drew a link cut in
# two as `[name` and `](url)`): OneTextPerBlock.
tlc_test(tlc_steer_place_witness_nocontinue SteerPlace witnesses/WSteerPlaceNoContinue.cfg invariant
         PROPERTY OneTextPerBlock)
foreach(seed 1 2 3)
    tlc_test(tlc_steer_place_trace_seed_${seed} SteerPlaceTrace SteerPlaceTrace.cfg pass SIMPLEWALK steer_place_walk
             DATA SteerPlaceTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_steer_place_trace_faulty_late_rejected SteerPlaceTrace SteerPlaceTrace.cfg deadlock
         SIMPLEWALK steer_place_walk DATA SteerPlaceTraceData SEED 1 STEPS 400 FAULTY late)

# Messages between AIs (models/BusMail.tla; AIs living in Nexus, 2026-12-01): none lost, none twice, in order, the
# backlog in one turn, each with its send time, the startup text once, the restart notice only after a restart, and
# what the sender is told true. The spec on three messages; each reversed witness of the code before it rejected (one
# bug each: drop, busyError, overtake, oneByOne, arrival, everyTurn, kill, untracked, keepCut); the hub's and the
# supervisor's walks (bus_mail_walk, server restarts with a turn open among their steps) checked against the spec, and a
# walk whose hub is never told what was written, or whose restart puts nothing of the cut turn back, rejected.
tlc_test(tlc_bus_mail BusMail BusMail.cfg pass)
foreach(pair Drop:NoLoss BusyError:ReceiptTrue Overtake:InOrder OneByOne:OneTurnForTheBacklog Arrival:SentStamped
             EveryTurn:ContextOnce Kill:NoticeOnlyAfterRestart Untracked:StatusTrue KeepCut:NoneOnlyInACutTurn)
    string(REPLACE ":" ";" parts ${pair})
    list(GET parts 0 fault)
    list(GET parts 1 property)
    string(TOLOWER ${fault} lower)
    tlc_test(tlc_bus_mail_witness_${lower} BusMail witnesses/WBusMail${fault}.cfg invariant PROPERTY ${property})
endforeach()
foreach(seed 1 2 3)
    tlc_test(tlc_bus_mail_trace_seed_${seed} BusMailTrace BusMailTrace.cfg pass SIMPLEWALK bus_mail_walk
             DATA BusMailTraceData SEED ${seed} STEPS 120)
endforeach()
tlc_test(tlc_bus_mail_trace_faulty_untracked_rejected BusMailTrace BusMailTrace.cfg deadlock
         SIMPLEWALK bus_mail_walk DATA BusMailTraceData SEED 1 STEPS 120 FAULTY untracked)
tlc_test(tlc_bus_mail_trace_faulty_keepcut_rejected BusMailTrace BusMailTrace.cfg deadlock
         SIMPLEWALK bus_mail_walk DATA BusMailTraceData SEED 1 STEPS 120 FAULTY keepcut)
# The compaction bubble (models/Compaction.tla; Glenn, 2026-12-01: "Can we have compacting as a green bubble?"): the
# spec on three starts and ends, two turns, two driver exits and a server restart, every invariant; a reversed witness
# per bug class (a compaction left open by its turn's done or its driver's exit: NeverStuck; a second start opening a
# second: AtMostOne; an entry for a start or a failed end: OneEntryPerCompaction; the window stacking a run: OneBubble);
# the supervisor's walks (compaction_walk) checked against the spec, and a walk that never clears a compaction rejected.
tlc_test(tlc_compaction Compaction Compaction.cfg pass)
foreach(witness NoClearDone:NeverStuck NoClearExit:NeverStuck Twice:AtMostOne StartEntry:OneEntryPerCompaction
                FailEntry:OneEntryPerCompaction Stack:OneBubble)
    string(REPLACE ":" ";" parts ${witness})
    list(GET parts 0 name)
    list(GET parts 1 property)
    string(TOLOWER ${name} lower)
    tlc_test(tlc_compaction_witness_${lower} Compaction witnesses/WCompaction${name}.cfg invariant PROPERTY ${property})
endforeach()
foreach(seed 1 2 3)
    tlc_test(tlc_compaction_trace_seed_${seed} CompactionTrace CompactionTrace.cfg pass SIMPLEWALK compaction_walk
             DATA CompactionTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_compaction_trace_faulty_noclear_rejected CompactionTrace CompactionTrace.cfg deadlock
         SIMPLEWALK compaction_walk DATA CompactionTraceData SEED 1 STEPS 400 FAULTY noclear)

# Peer talk (docs/peer-talk.md, models/PeerTalk.tla): which entries are peer talk, and the window's fold over them. The
# spec at 5 entries per PR and 6 nightly, a reversed witness per bug class, and the supervisor's walks (peer_talk_walk)
# checked against the spec, with a walk that leaves a peer turn's mark on after the person writes into it rejected.
tlc_test(tlc_peer_talk PeerTalk PeerTalkSmall.cfg pass)
tlc_test(tlc_peer_talk_wide PeerTalk PeerTalk.cfg pass NIGHTLY)
tlc_test(tlc_peer_talk_witness_keeps PeerTalk witnesses/WPeerTalkKeeps.cfg invariant PROPERTY JoinedIsPerson)
tlc_test(tlc_peer_talk_witness_busmarks PeerTalk witnesses/WPeerTalkBusmarks.cfg invariant PROPERTY PersonTurnNeverPeer)
tlc_test(tlc_peer_talk_witness_foldall PeerTalk witnesses/WPeerTalkFoldall.cfg invariant PROPERTY FoldKeepsShown)
foreach(seed 1 2 3)
    tlc_test(tlc_peer_talk_trace_seed_${seed} PeerTalkTrace PeerTalkTrace.cfg pass SIMPLEWALK peer_talk_walk
             DATA PeerTalkTraceData SEED ${seed} STEPS 300)
endforeach()
tlc_test(tlc_peer_talk_trace_faulty_keeps_rejected PeerTalkTrace PeerTalkTrace.cfg deadlock
         SIMPLEWALK peer_talk_walk DATA PeerTalkTraceData SEED 1 STEPS 300 FAULTY keeps)

# Coming back (models/Ledger.tla, docs/coming-back.md; AIs living in Nexus, 2026-12-01): no message lost or given
# while the AI is off duty, the person's prompt always given, nothing steered into a turn while available, a
# declaration ended only by its release, the ledger true, the return summary exact and given after each interruption,
# the presence the AI's alone, a fresh conversation (new, or cleared by the person) owed nothing, and a summary that
# counts in one line only what an earlier one named, unchanged since, and never names that again. The spec on
# two messages and two declarations; each reversed witness rejected (one bug each); the hub's and the supervisor's
# walks (ledger_walk, with restarts and clears over the same store) checked against the spec, and a walk whose
# supervisor is blind to the presence rejected.
tlc_test(tlc_ledger Ledger Ledger.cfg pass)
foreach(pair DropOff:NoLoss DeliverOff:NoneWhileOff HoldPerson:PersonAlwaysGoes SteerAvailable:AvailableNoSteer
             Forget:NeverDroppedSilently Expire:NeverDroppedSilently Stale:LedgerTrue MailOnly:SummaryExact
             NoSummary:SummaryAfterInterruption NexusSets:OnlyTheAISetsPresence FreshToo:NoneWhenFresh
             FoldNew:FoldOnlyTold Reprint:NoReprint PerAI:FoldOnlyTold)
    string(REPLACE ":" ";" parts ${pair})
    list(GET parts 0 fault)
    list(GET parts 1 property)
    string(TOLOWER ${fault} lower)
    tlc_test(tlc_ledger_witness_${lower} Ledger witnesses/WLedger${fault}.cfg invariant PROPERTY ${property})
endforeach()
foreach(seed 1 2 3)
    tlc_test(tlc_ledger_trace_seed_${seed} LedgerTrace LedgerTrace.cfg pass SIMPLEWALK ledger_walk
             DATA LedgerTraceData SEED ${seed} STEPS 160)
endforeach()
tlc_test(tlc_ledger_trace_faulty_blind_rejected LedgerTrace LedgerTrace.cfg deadlock
         SIMPLEWALK ledger_walk DATA LedgerTraceData SEED 1 STEPS 160 FAULTY blind)
# The code's summaries with their marks broken by the walk (ledger_walk --faulty-never-fold, --faulty-fold-all): one that
# names again what it named, and one that counts what it never named, each rejected by the trace check.
tlc_test(tlc_ledger_trace_faulty_never_fold_rejected LedgerTrace LedgerTrace.cfg deadlock
         SIMPLEWALK ledger_walk DATA LedgerTraceData SEED 1 STEPS 160 FAULTY never-fold)
tlc_test(tlc_ledger_trace_faulty_fold_all_rejected LedgerTrace LedgerTrace.cfg deadlock
         SIMPLEWALK ledger_walk DATA LedgerTraceData SEED 1 STEPS 160 FAULTY fold-all)

# Placement (src/server/builds.h, docs/builds.md, models/placement):
#   unit        builds_test (builds_unit_*): the manifest, the hash, the evidence, the formats rule, the names in the
#               builds directory, prune's choice, the program's build. Text and decisions only: no files, clock or
#               sockets.
#   functional  builds_functional (builds_functional_*): the verbs on real files in a directory of the test's own (a
#               scratch HOME of its own; never ~/.nexus): a crash (a child process killed) at every step of place and of
#               current, then a fresh run; two placements and two switches at once, many rounds; untested, a tampered
#               file, a stale mark, a driver changed after its tests, all refused; prune with a build in use; a full
#               disk; a filesystem whose locks are not kept.
#   model       TLC: Placement.tla, its reversed witnesses, and the code's walks (builds_walk, functional: real files,
#               threads) checked against it; the faulty walks rejected.
#   model_nightly  Placement.tla on its larger instances (two actors two verbs each; one actor three verbs).
add_executable(builds_test builds_test.cpp)
target_link_libraries(builds_test PRIVATE nexus_builds)
target_compile_options(builds_test PRIVATE ${warnings})
foreach(group sha manifest evidence formats disk_formats names prune program helper)
    add_test(NAME builds_unit_${group} COMMAND builds_test ${group})
    set_tests_properties(builds_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

if(NOT WIN32)
    # Reading the image a reply names (src/server/reply_image.h) on real files: every way out of the root refused.
    add_executable(reply_image_functional reply_image_functional.cpp)
    target_link_libraries(reply_image_functional PRIVATE nexus_drivers)
    target_compile_options(reply_image_functional PRIVATE ${warnings})
    add_test(NAME reply_image_functional COMMAND reply_image_functional ${CMAKE_CURRENT_BINARY_DIR}/reply-image)
    set_tests_properties(reply_image_functional PROPERTIES LABELS functional TIMEOUT 60)

    add_executable(builds_functional builds_functional.cpp)
    target_link_libraries(builds_functional PRIVATE nexus_builds)
    target_compile_options(builds_functional PRIVATE ${warnings})
    foreach(case place_and_switch crash_place crash_switch crash_prune two_places two_switches refusals
                 prune_in_use disk_full unkept_locks hold help one_program stand_in)
        add_test(NAME builds_functional_${case} COMMAND builds_functional ${case}
                 ${CMAKE_CURRENT_BINARY_DIR}/builds-${case})
        set_tests_properties(builds_functional_${case} PROPERTIES LABELS functional TIMEOUT 120)
    endforeach()

    find_package(Threads REQUIRED)
    add_executable(builds_walk builds_walk.cpp)
    target_link_libraries(builds_walk PRIVATE nexus_builds Threads::Threads)
    target_compile_options(builds_walk PRIVATE ${warnings})
    add_dependencies(model_checks builds_walk builds_test)

    # TLC through the store's runner (tests/store/tlc.cmake) on models/placement.
    set(placement_models "${PROJECT_SOURCE_DIR}/models/placement")
    set(placement_tlc "${PROJECT_SOURCE_DIR}/tests/store/tlc.cmake")
    function(placement_tlc_test name cfg module expect)
        cmake_parse_arguments(T "NIGHTLY" "PROPERTY;WORKERS;CAP" "WALK" ${ARGN})
        if(NOT T_WORKERS)
            set(T_WORKERS 2)
        endif()
        set(label model)
        if(NOT T_CAP)
            set(T_CAP 60)
        endif()
        if(T_NIGHTLY)
            set(label model_nightly)
        endif()
        nexus_tlc_limits(${T_CAP} T_CAP ctest_timeout)
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${placement_models} -DMODULE=${module}
                 -DCFG=${cfg} -DEXPECT=${expect} -DWORKERS=${T_WORKERS} -DCAP=${T_CAP})
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_WALK)
            string(REPLACE ";" "," walk_args "${T_WALK}")
            list(APPEND defs -DWALK=$<TARGET_FILE:builds_walk> -DWALK_ARGS=${walk_args}
                 -DWALK_OUT=PlacementTraceData.tla)
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${placement_tlc})
        nexus_tlc_processors(${T_WORKERS} processors)
        set_tests_properties(${name} PROPERTIES LABELS ${label} ${ctest_timeout} PROCESSORS ${processors})
    endfunction()

    # The spec on its small instances, every invariant, and VerbsEnd under fairness.
    # spec: 306,768 states, 50 s on 4 workers, a shard of its own (ci.yml, placement-spec), capped at the shards' 80 s;
    # seq: 73,043 states, 9 s on 4 workers.
    placement_tlc_test(tlc_placement_spec Placement.cfg Placement pass WORKERS 4 CAP 80)
    placement_tlc_test(tlc_placement_seq PlacementSeq.cfg Placement pass WORKERS 4 NIGHTLY)
    placement_tlc_test(tlc_placement_large PlacementLarge.cfg Placement pass WORKERS 8 NIGHTLY CAP 600)
    placement_tlc_test(tlc_placement_seq_three PlacementSeqThree.cfg Placement pass WORKERS 8 NIGHTLY CAP 600)

    # Reversed witnesses: each broken variant must be rejected by the invariant named.
    placement_tlc_test(tlc_placement_witness_two_renames witnesses/PTwoRenames.cfg Placement invariant
                       PROPERTY PrevIsLastCurrent)
    placement_tlc_test(tlc_placement_witness_no_lock witnesses/PNoLock.cfg Placement invariant
                       PROPERTY PrevIsLastCurrent)
    placement_tlc_test(tlc_placement_witness_in_place witnesses/PInPlace.cfg Placement invariant
                       PROPERTY CurrentValid)
    placement_tlc_test(tlc_placement_witness_tested_program_only witnesses/PTestedProgramOnly.cfg Placement invariant
                       PROPERTY CurrentValid)
    placement_tlc_test(tlc_placement_witness_stale_marker witnesses/PStaleMarker.cfg Placement invariant
                       PROPERTY CurrentValid)
    placement_tlc_test(tlc_placement_witness_prune_in_use witnesses/PPruneInUse.cfg Placement invariant
                       PROPERTY InUseKept)
    placement_tlc_test(tlc_placement_witness_reuse_tmp witnesses/PReuseTmp.cfg Placement invariant
                       PROPERTY NamedWhole)
    placement_tlc_test(tlc_placement_witness_no_sync witnesses/PNoSync.cfg Placement invariant
                       PROPERTY NamedWhole)

    # Trace binding: the real code's walks on real files, each a behaviour of Placement.tla: a behaviour reaches the
    # trace's last record, which TLC reports as TraceUnfinished violated (PlacementTrace.tla says why).
    foreach(seed 1 2 3)
        placement_tlc_test(tlc_placement_trace_seed_${seed} PlacementTrace.cfg PlacementTrace invariant
                           PROPERTY TraceUnfinished WALK ${seed} 800)
    endforeach()
    # The binding can fail: each reversed fault's walk is not a behaviour of the spec. No behaviour reaches its end, so
    # TLC explores them all and ends with no error: `pass` here is the rejection. Each seed is one whose walk reaches
    # the fault (the trace is matched up to the step the fault changes, and no further): prune-in-use's needs a server
    # up on a build a prune would remove.
    foreach(fault_seed no-lock:1 no-sync:1 tested-program-only:1 reuse-tmp:1 prune-in-use:6 two-renames:1)
        string(REPLACE ":" ";" fs "${fault_seed}")
        list(GET fs 0 fault)
        list(GET fs 1 seed)
        placement_tlc_test(tlc_placement_trace_${fault}_rejected PlacementTrace.cfg PlacementTrace pass
                           WALK ${seed} 800 --fault ${fault})
    endforeach()
    # A walk cut short leaves its sealed builds writable, so its WORK, and a CI runner's checkout, can be emptied.
    add_test(NAME tlc_placement_walk_unsealed COMMAND ${CMAKE_COMMAND}
             -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/tlc_placement_walk_unsealed -DMODELS=${placement_models}
             -DTLC=${placement_tlc} -P ${PROJECT_SOURCE_DIR}/tests/store/tlc_unsealed.cmake)
    set_tests_properties(tlc_placement_walk_unsealed PROPERTIES LABELS model TIMEOUT 60)
endif()

# One pass of nexus-server's loop (models/LoopPass.tla): tick, hold, apply, flush, release, state and crashes.
# Per commit, MCLoopPass.cfg (22,500 distinct states, with Converges) runs in loop-pass-spec (SHARD: 80 s cap, no
# walk build), and MCLoopPassTwo.cfg (58,851 distinct states), all fourteen reversed witnesses, five seeded code walks
# and five faulty walks run in loop-pass-rest. Nightly, MCLoopPassWide.cfg (113,337 distinct states) and
# MCLoopPassThree.cfg (681,678 distinct states).
tlc_test(tlc_loop_pass_spec MCLoopPass MCLoopPass.cfg pass WORKERS 4 SHARD)
tlc_test(tlc_loop_pass_two  MCLoopPass MCLoopPassTwo.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_loop_pass_wide  MCLoopPass MCLoopPassWide.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_loop_pass_three MCLoopPass MCLoopPassThree.cfg pass WORKERS 8 NIGHTLY)

tlc_test(tlc_loop_pass_witness_release_before_flush WLoopReleaseBeforeFlush WLoopReleaseBeforeFlush.cfg invariant
         PROPERTY PromptAtMostOnce)
tlc_test(tlc_loop_pass_witness_state_before_flush   WLoopStateBeforeFlush   WLoopStateBeforeFlush.cfg   invariant
         PROPERTY LinkStateDurable)
tlc_test(tlc_loop_pass_witness_tick_before_flush    WLoopTickBeforeFlush    WLoopTickBeforeFlush.cfg    invariant
         PROPERTY AckedOnlyDurable)
tlc_test(tlc_loop_pass_witness_no_hold              WLoopNoHold              WLoopNoHold.cfg              invariant
         PROPERTY PromptAtMostOnce)
tlc_test(tlc_loop_pass_witness_release_on_fail      WLoopReleaseOnFail      WLoopReleaseOnFail.cfg      invariant
         PROPERTY DriverOnlyDurable)
tlc_test(tlc_loop_pass_witness_tick_on_fail         WLoopTickOnFail         WLoopTickOnFail.cfg         invariant
         PROPERTY AckedOnlyDurable)
tlc_test(tlc_loop_pass_witness_reset_applier        WLoopResetApplier        WLoopResetApplier.cfg        invariant
         PROPERTY ExactlyOnce)
tlc_test(tlc_loop_pass_witness_no_tick              WLoopNoTick              WLoopNoTick.cfg              liveness
         PROPERTY Converges)
tlc_test(tlc_loop_pass_witness_turn_reuse           WLoopTurnReuse           WLoopTurnReuse.cfg           invariant
         PROPERTY TurnsIncrease)
tlc_test(tlc_loop_pass_witness_crash_drops_durable  WLoopCrashDropsDurable  WLoopCrashDropsDurable.cfg  action
         PROPERTY DurableMonotonic)
tlc_test(tlc_loop_pass_witness_out_before_flush     WLoopOutBeforeFlush     WLoopOutBeforeFlush.cfg     action
         PROPERTY NoOutBeforeFlush)
tlc_test(tlc_loop_pass_witness_resume_as_person     WLoopResumeAsPerson     WLoopResumeAsPerson.cfg     invariant
         PROPERTY NoSystemPromptAsPerson)
# The return summary after the server starts again (models/Ledger.tla, docs/coming-back.md): said once, and said.
tlc_test(tlc_loop_pass_witness_summary_every_turn   WLoopSummaryEveryTurn   WLoopSummaryEveryTurn.cfg   invariant
         PROPERTY SummaryOncePerReturn)
tlc_test(tlc_loop_pass_witness_summary_never        WLoopSummaryNever        WLoopSummaryNever.cfg        invariant
         PROPERTY SummaryAfterReturn)

foreach(seed 1 2 3 4 5)
    tlc_test(tlc_loop_pass_trace_seed_${seed} LoopPassTrace LoopPassTrace.cfg pass PASSWALK SEED ${seed} STEPS 250)
endforeach()
foreach(fault release-before-flush state-before-flush tick-before-flush no-hold release-on-fail)
    tlc_test(tlc_loop_pass_trace_faulty_${fault}_rejected LoopPassTrace LoopPassTrace.cfg deadlock
             PASSWALK SEED 1 STEPS 80 FAULTY ${fault})
endforeach()

# Handover (src/server/handover.h, src/server/drain.h, docs/builds.md, models/handover):
#   unit        handover_test (handover_unit_*): Drain, status second-line formatting/parsing, StateRecord codec,
#               handover/drain/legacy/cold-start over MemFs, broken-build rollback, cut-and-resume at every hook step
#               and every MemFs::fail_at + crash point, and refusals. No real files, processes, sockets or clock.
#   functional  handover_functional (handover_functional_*): two-build drain (idle, open turn with durable store commit,
#               drain deadline, pre-drain legacy stop), broken-build rollback (crash and hung store-lock holder),
#               fork/_exit crash at every hook step followed by resume, concurrent handovers, and unlockable filesystem
#               refusals.
#   model       TLC: Handover.tla (spec, cut-and-resume, legacy, and both again where a launchd agent's supervisor
#               runs the server, and a person's stop), 16 reversed witnesses, and handover_walk traces (with and
#               without --agent) checked against HandoverTrace.tla (plus 17 faulty walks rejected; from seed 20 builds
#               1 and 2 take a swap).
#   model_nightly  Handover.tla on its larger two-actor, two-command, two-crash instance.
add_executable(handover_test handover_test.cpp)
target_link_libraries(handover_test PRIVATE nexus_handover)
target_compile_options(handover_test PRIVATE ${warnings})
foreach(group drain state handover rollback crash refusals agent swap)
    add_test(NAME handover_unit_${group} COMMAND handover_test ${group})
    set_tests_properties(handover_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
# A start goes through the launch agent that runs the server (src/server/launch_agent.h): its decisions.
add_executable(launch_agent_test launch_agent_test.cpp)
target_link_libraries(launch_agent_test PRIVATE nexus_handover)
target_compile_options(launch_agent_test PRIVATE ${warnings})
add_test(NAME launch_agent_unit COMMAND launch_agent_test)
set_tests_properties(launch_agent_unit PROPERTIES LABELS unit TIMEOUT 30)

if(NOT WIN32)
    add_executable(nexus_fake_build_server fake_build_server.cpp)
    target_link_libraries(nexus_fake_build_server PRIVATE nexus_supervision nexus_handover nexus_builds nexus_store)
    target_compile_options(nexus_fake_build_server PRIVATE ${warnings})
    # Linked without what it never runs or reads (unreferenced code, symbols): every case places it as a build, which
    # copies and hashes it several times (stage, place, current, each server's hold), and starts it once per server.
    # At -O0 it was 31 MB on Linux, 25 MB on macOS (2026-12-04).
    if(APPLE)
        target_link_options(nexus_fake_build_server PRIVATE -Wl,-dead_strip -Wl,-x -Wl,-S)
    else()
        target_link_options(nexus_fake_build_server PRIVATE -Wl,--gc-sections -s)
    endif()

    add_executable(nexus_fake_launchd fake_launchd.cpp)
    target_compile_options(nexus_fake_launchd PRIVATE ${warnings})

    add_executable(handover_functional handover_functional.cpp)
    target_link_libraries(handover_functional PRIVATE nexus_supervision nexus_handover nexus_builds nexus_store)
    target_compile_options(handover_functional PRIVATE ${warnings})
    add_dependencies(handover_functional nexus_fake_build_server nexus_fake_launchd)

    string(MD5 handover_build_hash "${CMAKE_BINARY_DIR}")
    string(SUBSTRING "${handover_build_hash}" 0 10 handover_build_hash)
    set(handover_func_base "${NEXUS_SOCKET_TEMP}/nexus-ho-${handover_build_hash}")
    foreach(case drain_idle_and_turn drain_deadline_and_legacy rollback_crash_and_hang crash_every_step
                 concurrent_and_locks launch_agent launch_agent_supervise)
        add_test(NAME handover_functional_${case} COMMAND handover_functional
                 $<TARGET_FILE:nexus_fake_build_server> ${case} ${handover_func_base}-${case})
        set_tests_properties(handover_functional_${case} PROPERTIES LABELS functional TIMEOUT 120)
    endforeach()

    add_executable(handover_walk handover_walk.cpp)
    target_link_libraries(handover_walk PRIVATE nexus_handover nexus_builds nexus_store Threads::Threads)
    target_compile_options(handover_walk PRIVATE ${warnings})
    add_dependencies(model_checks handover_walk handover_test)

    set(handover_models "${PROJECT_SOURCE_DIR}/models/handover")
    function(handover_tlc_test name cfg module expect)
        cmake_parse_arguments(T "NIGHTLY" "PROPERTY;WORKERS;CAP" "WALK" ${ARGN})
        if(NOT T_WORKERS)
            set(T_WORKERS 2)
        endif()
        set(label model)
        if(NOT T_CAP)
            set(T_CAP 60)
        endif()
        if(T_NIGHTLY)
            set(label model_nightly)
        endif()
        nexus_tlc_limits(${T_CAP} T_CAP ctest_timeout)
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${handover_models} -DMODULE=${module}
                 -DCFG=${cfg} -DEXPECT=${expect} -DWORKERS=${T_WORKERS} -DCAP=${T_CAP})
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_WALK)
            string(REPLACE ";" "," walk_args "${T_WALK}")
            list(APPEND defs -DWALK=$<TARGET_FILE:handover_walk> -DWALK_ARGS=${walk_args}
                 -DWALK_OUT=HandoverTraceData.tla)
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${placement_tlc})
        nexus_tlc_processors(${T_WORKERS} processors)
        set_tests_properties(${name} PROPERTIES LABELS ${label} ${ctest_timeout} PROCESSORS ${processors})
    endfunction()

    handover_tlc_test(tlc_handover_spec Handover.cfg Handover pass WORKERS 4 CAP 80)
    handover_tlc_test(tlc_handover_cut_resume HandoverCutResume.cfg Handover pass WORKERS 4 CAP 80)
    handover_tlc_test(tlc_handover_legacy HandoverLegacy.cfg Handover pass WORKERS 4 CAP 80)
    handover_tlc_test(tlc_handover_large HandoverLarge.cfg Handover pass WORKERS 8 NIGHTLY CAP 600)
    # A turn and background agents on the server at once (every other instance begins at most one piece of work).
    handover_tlc_test(tlc_handover_turn_and_agents HandoverTurnAndAgents.cfg Handover pass WORKERS 4 NIGHTLY CAP 600)
    # Where a launchd agent's supervisor runs the server: starts handed to it, the lock with them (Sup, Await).
    handover_tlc_test(tlc_handover_agent HandoverAgent.cfg Handover pass WORKERS 4 CAP 120 NIGHTLY)
    handover_tlc_test(tlc_handover_agent_cut_resume HandoverAgentCutResume.cfg Handover pass WORKERS 4 CAP 80 NIGHTLY)
    # The person's `nexus-server stop` around a handover: the supervisor honours it only with no handover unfinished.
    handover_tlc_test(tlc_handover_agent_stop HandoverAgentStop.cfg Handover pass WORKERS 4 CAP 80 NIGHTLY)
    # A launch agent's supervisor that cannot read build 2: a handover to 2 is refused before anything changes.
    handover_tlc_test(tlc_handover_agent_unread HandoverAgentUnread.cfg Handover pass WORKERS 4 CAP 120 NIGHTLY)
    # The swap (docs/builds.md "The swap"): the running server execs the target in place with its drivers.
    handover_tlc_test(tlc_handover_swap HandoverSwap.cfg Handover pass WORKERS 4 CAP 80 NIGHTLY)
    handover_tlc_test(tlc_handover_swap_cut_resume HandoverSwapCutResume.cfg Handover pass WORKERS 4 CAP 80)
    # Both swap builds work: the adopt is reached (witness swap_adopts_work) and every property holds over it.
    handover_tlc_test(tlc_handover_swap_works HandoverSwapWorks.cfg Handover pass WORKERS 4 CAP 80 NIGHTLY)
    handover_tlc_test(tlc_handover_witness_swap_adopts_work witnesses/HSwapAdoptsWork.cfg Handover action
                      PROPERTY SwapNeverAdoptsWork)
    handover_tlc_test(tlc_handover_agent_swap HandoverAgentSwap.cfg Handover pass WORKERS 4 CAP 180 NIGHTLY)
    handover_tlc_test(tlc_handover_agent_swap_wide HandoverAgentSwapWide.cfg Handover pass WORKERS 8 NIGHTLY CAP 600)
    handover_tlc_test(tlc_handover_witness_await_superseded_fails witnesses/HAwaitSupersededFails.cfg Handover temporal
                      PROPERTY StartServes)

    handover_tlc_test(tlc_handover_witness_no_lock witnesses/HNoLock.cfg Handover invariant
                      PROPERTY OneHandover)
    handover_tlc_test(tlc_handover_witness_no_sync witnesses/HNoSync.cfg Handover invariant
                      PROPERTY IdleCurrentWorks)
    handover_tlc_test(tlc_handover_witness_in_memory_only witnesses/HInMemoryOnly.cfg Handover invariant
                      PROPERTY IdleCurrentWorks)
    handover_tlc_test(tlc_handover_witness_overwrite_prev witnesses/HOverwritePrev.cfg Handover invariant
                      PROPERTY StateValid)
    handover_tlc_test(tlc_handover_witness_no_rollback witnesses/HNoRollback.cfg Handover invariant
                      PROPERTY IdleCurrentWorks)
    handover_tlc_test(tlc_handover_witness_stop_cuts witnesses/HStopCutsTurn.cfg Handover action
                      PROPERTY DrainCutsOnlyLate)
    handover_tlc_test(tlc_handover_witness_stop_idle witnesses/HStopIdleNonLegacy.cfg Handover action
                      PROPERTY StopOnlyLegacy)
    handover_tlc_test(tlc_handover_witness_no_drain_deadline witnesses/HNoDrainDeadline.cfg Handover temporal
                      PROPERTY HandoverEnds)
    handover_tlc_test(tlc_handover_witness_untested_target witnesses/HUntestedTarget.cfg Handover invariant
                      PROPERTY CurrentTested)
    handover_tlc_test(tlc_handover_witness_serve_broken witnesses/HServeBroken.cfg Handover invariant
                      PROPERTY NeverServesBroken)
    handover_tlc_test(tlc_handover_witness_resume_ignores_state witnesses/HResumeIgnoresState.cfg Handover temporal
                      PROPERTY AlwaysRecoversToServing)
    handover_tlc_test(tlc_handover_witness_cut_at_deadline witnesses/HCutAtDeadline.cfg Handover action
                      PROPERTY NeverCutsWork)
    handover_tlc_test(tlc_handover_witness_agents_ignored witnesses/HIgnoresAgents.cfg Handover action
                      PROPERTY NeverCutsWork)
    handover_tlc_test(tlc_handover_witness_defer_stops witnesses/HDeferStops.cfg Handover action
                      PROPERTY NeverCutsWork)
    handover_tlc_test(tlc_handover_witness_hold_lock_start witnesses/HHoldLockStart.cfg Handover temporal
                      PROPERTY StartServes)
    handover_tlc_test(tlc_handover_witness_interrupt_marks_stopped witnesses/HInterruptMarksStopped.cfg Handover
                      invariant PROPERTY ServingOrRestarting)
    handover_tlc_test(tlc_handover_witness_swap_drops witnesses/HSwapDropsDrivers.cfg Handover action
                      PROPERTY SwapKeepsWork)
    handover_tlc_test(tlc_handover_witness_swap_resends witnesses/HSwapResends.cfg Handover invariant
                      PROPERTY PromptOnce)
    handover_tlc_test(tlc_handover_witness_swap_as_person witnesses/HSwapAsPerson.cfg Handover invariant
                      PROPERTY NothingAsPerson)
    handover_tlc_test(tlc_handover_witness_swap_to_older witnesses/HSwapToOlder.cfg Handover invariant
                      PROPERTY NoOrphanDriver)
    handover_tlc_test(tlc_handover_witness_swap_keeps_drain witnesses/HSwapKeepsDrain.cfg Handover invariant
                      PROPERTY SwapNotDraining)
    handover_tlc_test(tlc_handover_witness_held_is_gap witnesses/HHeldIsGap.cfg Handover action
                      PROPERTY NoFailMidSwap)
    handover_tlc_test(tlc_handover_witness_interrupt_swaps witnesses/HInterruptSwaps.cfg Handover action
                      PROPERTY InterruptNeverSwaps)
    handover_tlc_test(tlc_handover_witness_swap_present_first witnesses/HSwapPresentFirst.cfg Handover invariant
                      PROPERTY NoOrphanDriver)
    handover_tlc_test(tlc_handover_witness_swap_refused_ends witnesses/HSwapRefusedEnds.cfg Handover action
                      PROPERTY NeverCutsWork)
    handover_tlc_test(tlc_handover_witness_hold_lock_start_swap witnesses/HHoldLockStartSwap.cfg Handover temporal
                      PROPERTY StartServes)
    handover_tlc_test(tlc_handover_witness_starter_unread witnesses/HStarterUnread.cfg Handover invariant
                      PROPERTY ServingOrRestarting)

    foreach(seed 1 2 3 9)
        handover_tlc_test(tlc_handover_trace_seed_${seed} HandoverTrace.cfg HandoverTrace invariant
                          PROPERTY TraceUnfinished WALK ${seed} 600)
    endforeach()
    foreach(fault_seed no-lock:1 no-sync:1 in-memory-only:1 overwrite-prev:2 no-rollback:1 stop-cuts:1
                       allow-untested:1 serve-broken:1 cut-at-deadline:1 agents-ignored:7 defer-stops:8)
        string(REPLACE ":" ";" fs "${fault_seed}")
        list(GET fs 0 fault)
        list(GET fs 1 seed)
        handover_tlc_test(tlc_handover_trace_${fault}_rejected HandoverTrace.cfg HandoverTrace pass
                          WALK ${seed} 600 --fault ${fault})
    endforeach()
    # The launch agent's supervisor as a third actor (handover_walk --agent), and the start awaited under the lock.
    foreach(seed 1 2 3 9)
        handover_tlc_test(tlc_handover_trace_agent_seed_${seed} HandoverTrace.cfg HandoverTrace invariant
                          PROPERTY TraceUnfinished WALK ${seed} 600 --agent)
    endforeach()
    # The swap (seeds from 20: builds 1 and 2 take one; Handover.tla SrvSwap): walks that swap with work running, and
    # the four swap witnesses put back, each rejected (seed 23 reaches every one in 1500 steps: a target that drops
    # the drivers, one that writes the open turn's prompt again, one that re-applies settings as the person's, and
    # a swap to a build that takes none, which leaves the drivers running unowned).
    foreach(seed 22 23)
        handover_tlc_test(tlc_handover_trace_swap_seed_${seed} HandoverTrace.cfg HandoverTrace invariant
                          PROPERTY TraceUnfinished WALK ${seed} 1500)
    endforeach()
    handover_tlc_test(tlc_handover_trace_swap_agent_seed_28 HandoverTrace.cfg HandoverTrace invariant
                      PROPERTY TraceUnfinished WALK 28 1500 --agent)
    foreach(fault swap-to-older swap-drops swap-resends swap-as-person interrupt-swaps)
        handover_tlc_test(tlc_handover_trace_${fault}_rejected HandoverTrace.cfg HandoverTrace pass
                          WALK 23 1500 --fault ${fault})
    endforeach()
    handover_tlc_test(tlc_handover_trace_hold-lock-start_rejected HandoverTrace.cfg HandoverTrace pass
                      WALK 1 600 --agent --fault hold-lock-start)
    handover_tlc_test(tlc_handover_trace_stop-marks_rejected HandoverTrace.cfg HandoverTrace pass
                      WALK 10 600 --agent --fault stop-marks)
    # Seed 11: the launch agent's supervisor cannot read build 2 (Handover.tla SupReads); the handover refuses it.
    handover_tlc_test(tlc_handover_trace_agent_seed_11 HandoverTrace.cfg HandoverTrace invariant
                      PROPERTY TraceUnfinished WALK 11 600 --agent)
    handover_tlc_test(tlc_handover_trace_starter-unread_rejected HandoverTrace.cfg HandoverTrace pass
                      WALK 11 600 --agent --fault starter-unread)
endif()

# Supervision (src/server/supervision.h, src/server/supervise_state.h, docs/builds.md, models/supervision):
#   unit        supervision_test (supervision_unit_*): SuperviseState codec and atomic updates, deterministic systemd
#               unit and launchd plist generation and escaping, cold start / drain-restart (75) / stop-stays-stopped (0)
#               / --start, post-start failure rollback with stability window, dual-broken shunning and halt bound (78),
#               and MemFs fail_at + crash recovery sweeps. No real files, processes, sockets or sleeps.
#   functional  supervision_functional (supervision_functional_*): real supervise child processes over real sockets and
#               OS locks in isolated temp dirs (start/stop/--start/SIGTERM, drain handover + adopted crash recovery,
#               post-SERVING crash triggering automatic rollback to previous, dual-broken halt without ping-pong,
#               offline unit generation/verification, busy lock, and unlockable filesystem refusals).
#   model       TLC: Supervision.tla (spec, post-start rollback, dual-fail, swap, unreadable), 12 reversed witnesses, and
#               supervision_walk traces checked against SupervisionTrace.tla (plus 10 faulty walks rejected).
#   model_nightly  Supervision.tla on its larger 3-build, 2-handover, 2-supervisor-death instance.
add_executable(supervision_test supervision_test.cpp)
target_link_libraries(supervision_test PRIVATE nexus_supervision)
target_compile_options(supervision_test PRIVATE ${warnings})
foreach(group state units lifecycle handover_stop rollback dual_fail crash unreadable swap_adopted)
    add_test(NAME supervision_unit_${group} COMMAND supervision_test ${group})
    set_tests_properties(supervision_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

# The time at the start of every line of server.log (src/server/log_stamp.h): unit, time an argument.
add_executable(log_stamp_test log_stamp_test.cpp)
target_link_libraries(log_stamp_test PRIVATE nexus_supervision)
target_compile_options(log_stamp_test PRIVATE ${warnings})
foreach(group format lines whole)
    add_test(NAME log_stamp_unit_${group} COMMAND log_stamp_test ${group})
    set_tests_properties(log_stamp_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
add_test(NAME log_stamp_functional_inherited COMMAND log_stamp_test inherited)
set_tests_properties(log_stamp_functional_inherited PROPERTIES LABELS functional TIMEOUT 30)

if(NOT WIN32)
    add_executable(supervision_functional supervision_functional.cpp)
    target_link_libraries(supervision_functional PRIVATE nexus_supervision nexus_handover nexus_builds nexus_store)
    target_compile_options(supervision_functional PRIVATE ${warnings})
    add_dependencies(supervision_functional nexus_fake_build_server)

    set(supervision_func_base "${NEXUS_SOCKET_TEMP}/nexus-sup-${handover_build_hash}")
    foreach(case start_and_stop drain_handover post_start_rollback dual_fail_halt units_and_locks swap_keeps_current
                 spawn_sees_swapped abandoned)
        add_test(NAME supervision_functional_${case} COMMAND supervision_functional
                 $<TARGET_FILE:nexus_fake_build_server> ${case} ${supervision_func_base}-${case})
        set_tests_properties(supervision_functional_${case} PROPERTIES LABELS functional TIMEOUT 120)
    endforeach()
    # Every case ends with nothing it started alive (tests/server/test_leftovers.h). A case that ends with its supervisor
    # and server running, with the reaping taken out (NEXUS_PLANT_NO_REAP=1, as before 2026-12-03), must fail by it.
    add_test(NAME supervision_functional_abandoned_leaks_detected COMMAND supervision_functional
             $<TARGET_FILE:nexus_fake_build_server> abandoned ${supervision_func_base}-abandoned-planted)
    set_tests_properties(supervision_functional_abandoned_leaks_detected PROPERTIES LABELS functional TIMEOUT 120
        ENVIRONMENT NEXUS_PLANT_NO_REAP=1 PASS_REGULAR_EXPRESSION "still alive")

    add_executable(supervision_walk supervision_walk.cpp)
    target_link_libraries(supervision_walk PRIVATE nexus_supervision nexus_handover nexus_builds nexus_store
                          Threads::Threads)
    target_compile_options(supervision_walk PRIVATE ${warnings})
    add_dependencies(model_checks supervision_walk supervision_test)

    set(supervision_models "${PROJECT_SOURCE_DIR}/models/supervision")
    function(supervision_tlc_test name cfg module expect)
        cmake_parse_arguments(T "NIGHTLY" "PROPERTY;WORKERS;CAP" "WALK" ${ARGN})
        if(NOT T_WORKERS)
            set(T_WORKERS 2)
        endif()
        set(label model)
        if(NOT T_CAP)
            set(T_CAP 60)
        endif()
        if(T_NIGHTLY)
            set(label model_nightly)
        endif()
        nexus_tlc_limits(${T_CAP} T_CAP ctest_timeout)
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${supervision_models} -DMODULE=${module}
                 -DCFG=${cfg} -DEXPECT=${expect} -DWORKERS=${T_WORKERS} -DCAP=${T_CAP})
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_WALK)
            string(REPLACE ";" "," walk_args "${T_WALK}")
            list(APPEND defs -DWALK=$<TARGET_FILE:supervision_walk> -DWALK_ARGS=${walk_args}
                 -DWALK_OUT=SupervisionTraceData.tla)
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${placement_tlc})
        nexus_tlc_processors(${T_WORKERS} processors)
        set_tests_properties(${name} PROPERTIES LABELS ${label} ${ctest_timeout} PROCESSORS ${processors})
    endfunction()

    supervision_tlc_test(tlc_supervision_spec Supervision.cfg Supervision pass WORKERS 4 CAP 80)
    supervision_tlc_test(tlc_supervision_rollback SupervisionRollback.cfg Supervision pass WORKERS 4 CAP 80)
    supervision_tlc_test(tlc_supervision_dual_fail SupervisionDualFail.cfg Supervision pass WORKERS 4 CAP 80)
    supervision_tlc_test(tlc_supervision_swap SupervisionSwap.cfg Supervision pass WORKERS 4 CAP 80)
    supervision_tlc_test(tlc_supervision_swap_rollback SupervisionSwapRollback.cfg Supervision pass WORKERS 4 CAP 80)
    supervision_tlc_test(tlc_supervision_unreadable SupervisionUnreadable.cfg Supervision pass WORKERS 4 CAP 80)
    supervision_tlc_test(tlc_supervision_large SupervisionLarge.cfg Supervision pass WORKERS 8 NIGHTLY CAP 600)

    supervision_tlc_test(tlc_supervision_witness_no_sup_lock witnesses/SNoSupLock.cfg Supervision invariant
                         PROPERTY OneSupervisor)
    supervision_tlc_test(tlc_supervision_witness_no_handover_lock witnesses/SNoHandoverLock.cfg Supervision invariant
                         PROPERTY HandoverSerialized)
    supervision_tlc_test(tlc_supervision_witness_serve_untested witnesses/SServeUntested.cfg Supervision invariant
                         PROPERTY CurrentTested)
    supervision_tlc_test(tlc_supervision_witness_stop_restarts witnesses/SStopRestarts.cfg Supervision action
                         PROPERTY StopStaysStopped)
    supervision_tlc_test(tlc_supervision_witness_drain_stops witnesses/SDrainStops.cfg Supervision action
                         PROPERTY DrainRestartsCurrent)
    supervision_tlc_test(tlc_supervision_witness_no_post_start_rollback witnesses/SNoPostStartRollback.cfg Supervision
                         temporal PROPERTY SettledHealthy)
    supervision_tlc_test(tlc_supervision_witness_ping_pong_rollback witnesses/SPingPongRollback.cfg Supervision action
                         PROPERTY NeverRollsBackToShunned)
    supervision_tlc_test(tlc_supervision_witness_in_memory_state witnesses/SInMemoryState.cfg Supervision action
                         PROPERTY NeverRollsBackToShunned)
    supervision_tlc_test(tlc_supervision_witness_no_halt_bound witnesses/SNoHaltBound.cfg Supervision temporal
                         PROPERTY SupervisorSettles)
    supervision_tlc_test(tlc_supervision_witness_swap_drains_current witnesses/SSwapDrainsCurrent.cfg Supervision action
                         PROPERTY NeverDrainsCurrent)
    supervision_tlc_test(tlc_supervision_witness_drain_kills witnesses/SDrainKills.cfg Supervision invariant
                         PROPERTY SupNeverCutsWork)
    supervision_tlc_test(tlc_supervision_witness_spawn_waits_spawned witnesses/SSpawnWaitsSpawned.cfg Supervision
                         invariant PROPERTY SupNeverCutsWork)
    supervision_tlc_test(tlc_supervision_witness_halt_stops_serving witnesses/SHaltStopsServing.cfg Supervision invariant
                         PROPERTY SupNeverCutsWork)
    supervision_tlc_test(tlc_supervision_witness_swap_not_adopted witnesses/SSwapNotAdopted.cfg Supervision temporal
                         PROPERTY SwapAdopted)

    foreach(seed 1 2 3 4 5)
        supervision_tlc_test(tlc_supervision_trace_seed_${seed} SupervisionTrace.cfg SupervisionTrace invariant
                             PROPERTY TraceUnfinished WALK ${seed} 350)
    endforeach()
    foreach(fault_seed no-sup-lock:1 no-handover-lock:1 drain-stops:1 stop-restarts:1 no-post-start-rollback:1
                       ping-pong-rollback:2 no-halt-bound:2 in-memory-state:1 serve-untested:1
                       halt-stops-serving:4)
        string(REPLACE ":" ";" fs "${fault_seed}")
        list(GET fs 0 fault)
        list(GET fs 1 seed)
        supervision_tlc_test(tlc_supervision_trace_${fault}_rejected SupervisionTrace.cfg SupervisionTrace pass
                             WALK ${seed} 350 --fault ${fault})
    endforeach()
endif()

# Store format against rollback (src/server/builds.h readDiskFormats, src/store/store.h, models/rollback): the unit
# checks are builds_test's disk_formats group.
if(NOT WIN32)
    add_executable(rollback_functional rollback_functional.cpp)
    target_link_libraries(rollback_functional PRIVATE nexus_builds nexus_durable)
    target_compile_options(rollback_functional PRIVATE ${warnings})
    add_test(NAME rollback_functional_formats COMMAND rollback_functional rollback_formats
             ${CMAKE_CURRENT_BINARY_DIR}/rollback-formats)
    set_tests_properties(rollback_functional_formats PROPERTIES LABELS functional TIMEOUT 120)

    add_executable(rollback_walk rollback_walk.cpp)
    target_link_libraries(rollback_walk PRIVATE nexus_builds)
    target_compile_options(rollback_walk PRIVATE ${warnings})
    add_dependencies(model_checks rollback_walk builds_test)

    set(rollback_models "${PROJECT_SOURCE_DIR}/models/rollback")
    set(rollback_tlc "${PROJECT_SOURCE_DIR}/tests/store/tlc.cmake")
    function(rollback_tlc_test name cfg module expect)
        cmake_parse_arguments(T "" "PROPERTY;WORKERS;CAP" "WALK" ${ARGN})
        if(NOT T_WORKERS)
            set(T_WORKERS 2)
        endif()
        if(NOT T_CAP)
            set(T_CAP 60)
        endif()
        nexus_tlc_limits(${T_CAP} T_CAP ctest_timeout)
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${rollback_models} -DMODULE=${module}
                 -DCFG=${cfg} -DEXPECT=${expect} -DWORKERS=${T_WORKERS} -DCAP=${T_CAP})
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_WALK)
            string(REPLACE ";" "," walk_args "${T_WALK}")
            list(APPEND defs -DWALK=$<TARGET_FILE:rollback_walk> -DWALK_ARGS=${walk_args}
                 -DWALK_OUT=RollbackTraceData.tla)
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${rollback_tlc})
        nexus_tlc_processors(${T_WORKERS} processors)
        set_tests_properties(${name} PROPERTIES LABELS model ${ctest_timeout} PROCESSORS ${processors})
    endfunction()

    # The spec on its instance (builds 1..3, 7 operations).
    rollback_tlc_test(tlc_rollback_spec Rollback.cfg Rollback pass WORKERS 4)

    # Reversed witnesses: each broken variant must be rejected by the invariant named.
    rollback_tlc_test(tlc_rollback_witness_blind_back witnesses/MBlindBack.cfg Rollback invariant
                      PROPERTY CurAlwaysReadsStore)
    rollback_tlc_test(tlc_rollback_witness_multihop witnesses/MMultiHop.cfg Rollback invariant
                      PROPERTY CurAlwaysReadsStore)
    rollback_tlc_test(tlc_rollback_witness_refuse_unknown_change witnesses/MRefuseUnknownChange.cfg Rollback invariant
                      PROPERTY RollbackReadable)

    # Trace binding: walks of builds 1..3 on real files and locks, checked against Rollback.tla.
    foreach(seed 1 2 3)
        rollback_tlc_test(tlc_rollback_trace_seed_${seed} RollbackTrace.cfg RollbackTrace invariant
                          PROPERTY TraceUnfinished WALK ${seed} 300)
    endforeach()

    # Reversed fault walks: each diverges from Rollback.tla (Bug = "none"), so no behaviour reaches the end of the
    # trace (`pass` is rejection).
    foreach(fault blind-back multihop refuse-unknown-change)
        rollback_tlc_test(tlc_rollback_trace_${fault}_rejected RollbackTrace.cfg RollbackTrace pass
                          WALK 1 300 --fault ${fault})
    endforeach()
endif()

# Layer 6 end-to-end takeover composition & trace binding (models/takeover):
add_executable(takeover_test takeover_test.cpp)
target_link_libraries(takeover_test PRIVATE nexus_supervision nexus_handover nexus_builds nexus_store)
target_compile_options(takeover_test PRIVATE ${warnings})
foreach(group format_rollback_handover format_rollback_supervision format_refused_shuns_and_halts)
    add_test(NAME takeover_unit_${group} COMMAND takeover_test ${group})
    set_tests_properties(takeover_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

if(NOT WIN32)
    add_executable(takeover_functional takeover_functional.cpp)
    target_link_libraries(takeover_functional PRIVATE nexus_supervision nexus_handover nexus_builds nexus_store)
    target_compile_options(takeover_functional PRIVATE ${warnings})
    add_dependencies(takeover_functional nexus_fake_build_server)

    set(takeover_func_base "${NEXUS_SOCKET_TEMP}/nexus-tk-${handover_build_hash}")
    foreach(case e2e_old_layout_refused_handover_drain e2e_post_start_crash_format5_compat_rollback
                 e2e_breaking_format5_refuses_rollback_and_halts)
        add_test(NAME takeover_functional_${case} COMMAND takeover_functional
                 $<TARGET_FILE:nexus_fake_build_server> ${case} ${takeover_func_base}-${case})
        set_tests_properties(takeover_functional_${case} PROPERTIES LABELS functional TIMEOUT 120)
    endforeach()

    add_executable(takeover_walk takeover_walk.cpp)
    target_link_libraries(takeover_walk PRIVATE nexus_supervision nexus_handover nexus_builds nexus_store
                          Threads::Threads)
    target_compile_options(takeover_walk PRIVATE ${warnings})
    add_dependencies(model_checks takeover_walk takeover_test)

    set(takeover_models "${PROJECT_SOURCE_DIR}/models/takeover")
    function(takeover_tlc_test name cfg module expect)
        cmake_parse_arguments(T "NIGHTLY" "PROPERTY;WORKERS;CAP" "WALK" ${ARGN})
        if(NOT T_WORKERS)
            set(T_WORKERS 2)
        endif()
        set(label model)
        if(NOT T_CAP)
            set(T_CAP 60)
        endif()
        if(T_NIGHTLY)
            set(label model_nightly)
        endif()
        nexus_tlc_limits(${T_CAP} T_CAP ctest_timeout)
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${takeover_models} -DMODULE=${module}
                 -DCFG=${cfg} -DEXPECT=${expect} -DWORKERS=${T_WORKERS} -DCAP=${T_CAP})
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_WALK)
            string(REPLACE ";" "," walk_args "${T_WALK}")
            list(APPEND defs -DWALK=$<TARGET_FILE:takeover_walk> -DWALK_ARGS=${walk_args}
                 -DWALK_OUT=TakeoverTraceData.tla)
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${placement_tlc})
        nexus_tlc_processors(${T_WORKERS} processors)
        set_tests_properties(${name} PROPERTIES LABELS ${label} ${ctest_timeout} PROCESSORS ${processors})
    endfunction()

    takeover_tlc_test(tlc_takeover_spec Takeover.cfg Takeover pass WORKERS 4 CAP 80)
    takeover_tlc_test(tlc_takeover_format_rollback TakeoverFormatRollback.cfg Takeover pass WORKERS 4 CAP 80)
    takeover_tlc_test(tlc_takeover_large TakeoverLarge.cfg Takeover pass WORKERS 8 NIGHTLY CAP 600)

    takeover_tlc_test(tlc_takeover_witness_serve_untested witnesses/WTakeoverServeUntested.cfg Takeover invariant
                      PROPERTY CurrentAlwaysTested)
    takeover_tlc_test(tlc_takeover_witness_no_handover_lock witnesses/WTakeoverNoHandoverLock.cfg Takeover invariant
                      PROPERTY HandoverLockSerialized)
    takeover_tlc_test(tlc_takeover_witness_blind_rollback witnesses/WTakeoverBlindRollback.cfg Takeover invariant
                      PROPERTY NeverIncompatibleCurrent)
    takeover_tlc_test(tlc_takeover_witness_drain_cuts_turn witnesses/WTakeoverDrainCutsTurn.cfg Takeover action
                      PROPERTY OpenTurnPreserved)
    takeover_tlc_test(tlc_takeover_witness_stop_restarts witnesses/WTakeoverStopRestarts.cfg Takeover action
                      PROPERTY StopHonored)
    takeover_tlc_test(tlc_takeover_witness_drain_stops witnesses/WTakeoverDrainStops.cfg Takeover action
                      PROPERTY DrainNeverStops)
    takeover_tlc_test(tlc_takeover_witness_version_only_rollback witnesses/WTakeoverVersionOnlyRollback.cfg Takeover
                      temporal PROPERTY WorkingFallbackServes)
    takeover_tlc_test(tlc_takeover_witness_spin_on_format_refusal witnesses/WTakeoverSpinOnFormatRefusal.cfg Takeover
                      temporal PROPERTY SettlesOrHalts)

    foreach(seed 1 2 3 4)
        takeover_tlc_test(tlc_takeover_trace_seed_${seed} TakeoverTrace.cfg TakeoverTrace invariant
                          PROPERTY TraceUnfinished WALK ${seed} 120)
    endforeach()

    foreach(fault serve-untested no-handover-lock blind-rollback drain-cuts-turn stop-restarts drain-stops
                  version-only-rollback spin-on-format-refusal)
        takeover_tlc_test(tlc_takeover_trace_${fault}_rejected TakeoverTrace.cfg TakeoverTrace pass
                          WALK 1 120 --fault ${fault})
    endforeach()
endif()

add_executable(goals_test goals_test.cpp)
target_link_libraries(goals_test PRIVATE nexus_sync nexus_durable)
target_compile_options(goals_test PRIVATE ${warnings})
add_test(NAME server_unit_goals COMMAND goals_test)
set_tests_properties(server_unit_goals PROPERTIES LABELS unit TIMEOUT 30)
add_dependencies(model_checks goals_test)

# GreyCursorTrace.tla: the real state cursor (Supervisor::shownActivity, sync::cursorFrom, cursorLook) checked against
# GreyCursor.tla on four seeds, and the walks of the two ways it was broken rejected (a deadlock: no step of the spec,
# or an activity or look not the spec's): held work shown idle after a restart, and Lost drawn as the idle grey.
foreach(seed 1 2 3 4)
    tlc_test(tlc_grey_cursor_trace_seed_${seed} GreyCursorTrace GreyCursorTrace.cfg pass
             SIMPLEWALK grey_cursor_walk DATA GreyCursorTraceData SEED ${seed} STEPS 1000)
endforeach()
tlc_test(tlc_grey_cursor_trace_faulty_limit_idle_rejected GreyCursorTrace GreyCursorTrace.cfg deadlock
         SIMPLEWALK grey_cursor_walk DATA GreyCursorTraceData SEED 1 STEPS 1000 FAULTY limit-idle)
tlc_test(tlc_grey_cursor_trace_faulty_lost_solid_rejected GreyCursorTrace GreyCursorTrace.cfg deadlock
         SIMPLEWALK grey_cursor_walk DATA GreyCursorTraceData SEED 1 STEPS 1000 FAULTY lost-solid)

# OutOfCreditsTrace.tla: the real out-of-credits path (Supervisor with server/credits.h, shownInTranscript,
# sync::withCredits, and the hub over it with sync/credit_checks.h: the check of an account's credits at a person's
# switch, the lookups' results however late, the rotation, the reset times) checked against OutOfCredits.tla on four
# seeds, and the walks of the ways it can break rejected (a deadlock): a bubble per limit, a limit told in the
# transcript while out, the bubble kept once answered, a turn the person did not type opened before the reset time, a
# limit with no time writing over the known reset time (lost), a switch of account keeping the old account's credits
# and hold (switch), a lookup's result given to the account the session is on by then (stale), no bubble drawn from
# what is known (blind: the window before the check), an "out" answer kept past its reset time (reset), Fable's own
# limit taken as the account's (modelout), and a /model to another model that kept the model limit's hold (modelkept),
# and a turn the person did not type opened before a wait a provider stated with a rate limit (waitsent); the walks
# keep what comes during that wait and send it after (a wake, a bus message); and a /usage answered from an old reading
# while its lookup ran (oldanswer).
# Seeds whose walks reach every part, the model limit's and a restart while held too (the walk fails one that does not).
foreach(seed 2 107 198 240)
    tlc_test(tlc_out_of_credits_trace_seed_${seed} OutOfCreditsTrace OutOfCreditsTrace.cfg pass
             SIMPLEWALK credits_walk DATA OutOfCreditsTraceData SEED ${seed} STEPS 1000)
endforeach()
foreach(fault stack said stays sent lost switch red stale blind reset modelout modelkept waitsent forget trying oldanswer)
    tlc_test(tlc_out_of_credits_trace_faulty_${fault}_rejected OutOfCreditsTrace OutOfCreditsTrace.cfg deadlock
             SIMPLEWALK credits_walk DATA OutOfCreditsTraceData SEED 2 STEPS 1000 FAULTY ${fault})
endforeach()

# The swap's pure pieces (src/server/swap_record.h, docs/builds.md "The swap"): the record's codec and refusals, the
# driver reader's state, the supervisor's snapshot and adoption (replay equivalence), the services' slots.
add_executable(swap_record_test swap_record_test.cpp)
target_link_libraries(swap_record_test PRIVATE nexus_services)
target_compile_options(swap_record_test PRIVATE ${warnings})
foreach(group codec refusals reader supervisor services)
    add_test(NAME swap_unit_${group} COMMAND swap_record_test ${group})
    set_tests_properties(swap_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

# The swap's decisions and descriptors (src/server/swap.h): which builds take a swap and are swapped to (builds placed
# under the test's working directory), the swap point and verdict, the command line, the descriptors' kinds and
# close-on-exec, the record's unlinked file. No clock, sockets or exec.
add_executable(swap_test swap_test.cpp)
target_link_libraries(swap_test PRIVATE nexus_handover)
target_compile_options(swap_test PRIVATE ${warnings})
foreach(group decisions target check descriptors file)
    add_test(NAME swap_unit_${group} COMMAND swap_test ${group})
    set_tests_properties(swap_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

if(Python3_Interpreter_FOUND)
    add_test(NAME swap_unit_control_wiring COMMAND ${Python3_EXECUTABLE} -I
             ${CMAKE_CURRENT_SOURCE_DIR}/swap_control_wiring.py ${PROJECT_SOURCE_DIR}/src/server)
    set_tests_properties(swap_unit_control_wiring PROPERTIES LABELS unit TIMEOUT 30)
endif()

# The swap point (models/SwapPoint.tla): an exec never drops what the server holds and the record does not carry (a
# pasted value held for its file, a sign-in being cancelled, a config push), and never overrides a stop taken in its
# round. Four reversed witnesses, and swap_point_walk's traces of the server's own decision checked against
# SwapPointTrace.tla, with the faulty fillings of the swap point and the read-back inside the request rejected (a
# deadlock).
add_executable(swap_point_walk swap_point_walk.cpp)
target_link_libraries(swap_point_walk PRIVATE nexus_handover)
target_compile_options(swap_point_walk PRIVATE ${warnings})
add_dependencies(model_checks swap_point_walk)
tlc_test(tlc_swap_point SwapPoint SwapPoint.cfg pass)
tlc_test(tlc_swap_point_witness_held SwapPoint witnesses/WSwapPointHeld.cfg invariant PROPERTY ExecDropsNothing)
tlc_test(tlc_swap_point_witness_stop SwapPoint witnesses/WSwapPointStop.cfg invariant PROPERTY StopWins)
# The target's read-back off the loop (SwapCheck; the studio, 2026-12-04): read inside the request, a control request
# waits behind it (ControlAnswered); a swap point that does not wait for it execs a target not read back (ExecOnlyWhole).
tlc_test(tlc_swap_point_witness_inline SwapPoint witnesses/WSwapPointInline.cfg invariant PROPERTY ControlAnswered)
tlc_test(tlc_swap_point_witness_unchecked SwapPoint witnesses/WSwapPointUnchecked.cfg invariant PROPERTY ExecOnlyWhole)
foreach(seed 1 2 3 4 5 6)
    tlc_test(tlc_swap_point_trace_seed_${seed} SwapPointTrace SwapPointTrace.cfg pass
             SIMPLEWALK swap_point_walk DATA SwapPointTraceData SEED ${seed} STEPS 400)
endforeach()
# Seed 3 is the first whose walk execs over something held; seed 5 the first that execs in a round a stop was taken;
# seed 1 asks a swap, and with the read-back inside the request a control request waits behind it.
foreach(faulty held:3 stop:5 inline:1)
    string(REPLACE ":" ";" parts "${faulty}")
    list(GET parts 0 fault)
    list(GET parts 1 seed)
    tlc_test(tlc_swap_point_trace_faulty_${fault}_rejected SwapPointTrace SwapPointTrace.cfg deadlock
             SIMPLEWALK swap_point_walk DATA SwapPointTraceData SEED ${seed} STEPS 400 FAULTY ${fault})
endforeach()

# The drivers' side of the swap (src/server/drivers.h swappable, swapSessions, adopt): a turn cut mid-line and adopted
# by a new Drivers over the same store and driver, in memory, then held equal to a run with no swap to its done; and
# a driver of the build before retired at its next idle point, the next prompt starting one of the new build, told the
# new build's helpers (stale_idle, stale_working).
add_executable(drivers_swap_test drivers_swap_test.cpp)
target_link_libraries(drivers_swap_test PRIVATE nexus_drivers nexus_durable)
target_compile_options(drivers_swap_test PRIVATE ${warnings})
foreach(group midturn refusals presentfirst relay newconfig stale_idle stale_working queued_goal stale_kept_claude stale_held
        pinned_claude archived loaded_held version discord availability)
    add_test(NAME swap_unit_drivers_${group} COMMAND drivers_swap_test ${group})
    set_tests_properties(swap_unit_drivers_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

# The swap record's sessions (models/SwapAdopt.tla; the studio, 2026-12-05: a session archived with Command-W was named
# in the record and both images refused it, ending every driver): the record names only open sessions, no swap point
# while a closed session's driver is still ending, and an entry that cannot be adopted is dropped alone. Four reversed
# witnesses, and swap_adopt_walk's traces of the real drivers checked against SwapAdoptTrace.tla, with each planted
# fault's walk rejected (a deadlock).
add_executable(swap_adopt_walk swap_adopt_walk.cpp)
target_link_libraries(swap_adopt_walk PRIVATE nexus_drivers nexus_durable)
target_compile_options(swap_adopt_walk PRIVATE ${warnings})
add_dependencies(model_checks swap_adopt_walk)
tlc_test(tlc_swap_adopt SwapAdopt SwapAdopt.cfg pass)
foreach(witness RecordClosed:RecordHeld AllOrNone:SwapKeepsAdoptable Before:SwapKeepsAdoptable ClosedLive:NoOrphan
        DropEarly:SwapKeepsAdoptable DroppedIdle:NoStranded)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 property)
    string(TOLOWER "${fault}" lower)
    tlc_test(tlc_swap_adopt_witness_${lower} SwapAdopt witnesses/WSwapAdopt${fault}.cfg invariant PROPERTY ${property})
endforeach()
foreach(seed 1 2 3 4 5 6 7 8)
    tlc_test(tlc_swap_adopt_trace_seed_${seed} SwapAdoptTrace SwapAdoptTrace.cfg pass
             SIMPLEWALK swap_adopt_walk DATA SwapAdoptTraceData SEED ${seed} STEPS 300)
endforeach()
# Seed 1 swaps around an archived session (record-closed), spoils an entry's reader (all-or-none), swaps while an
# archived session's driver is still ending (closed-live), and restarts a spoiled entry's open session (dropped-idle).
foreach(faulty record-closed:1 all-or-none:1 closed-live:1 dropped-idle:1)
    string(REPLACE ":" ";" parts "${faulty}")
    list(GET parts 0 fault)
    list(GET parts 1 seed)
    tlc_test(tlc_swap_adopt_trace_faulty_${fault}_rejected SwapAdoptTrace SwapAdoptTrace.cfg deadlock
             SIMPLEWALK swap_adopt_walk DATA SwapAdoptTraceData SEED ${seed} STEPS 300 FAULTY ${fault})
endforeach()

# A driver that stops reading its input (src/server/drivers.cpp flushInput): taken as broken past Options::maxInput
# bytes waiting for it, in memory.
add_executable(drivers_input_test drivers_input_test.cpp)
target_link_libraries(drivers_input_test PRIVATE nexus_drivers nexus_durable)
target_compile_options(drivers_input_test PRIVATE ${warnings})
add_test(NAME drivers_unit_input_bound COMMAND drivers_input_test)
set_tests_properties(drivers_unit_input_bound PROPERTIES LABELS unit TIMEOUT 30)

# A walled AI starts only while each directory its wall grants it to write is the directory itself (policy/host.h
# grantRootsRefusal, drivers.cpp ownTemp): its own, its memory and its temporary directory, each as a link, through
# Drivers' own start; real directories and links in a directory of the test's own, no process, no clock.
add_executable(drivers_grant_root_test drivers_grant_root_test.cpp)
target_link_libraries(drivers_grant_root_test PRIVATE nexus_drivers nexus_durable)
target_compile_options(drivers_grant_root_test PRIVATE ${warnings})
add_test(NAME drivers_unit_grant_roots COMMAND drivers_grant_root_test)
set_tests_properties(drivers_unit_grant_roots PROPERTIES LABELS unit TIMEOUT 30)

# Every admin check gives one answer (server/driver_table.h isAdmin): the driver's --no-sandbox and limit, who's seat,
# the mail and Bluesky calls' admin, nexus_bus_status start and check-ais agree for an admin primary conversation
# (primary-admin), a sandboxed one, ais.json's admin and a plain AI; in memory.
add_executable(admin_checks_test admin_checks_test.cpp)
target_link_libraries(admin_checks_test PRIVATE nexus_drivers nexus_durable nexus_ai_health)
target_compile_options(admin_checks_test PRIVATE ${warnings})
foreach(case admin_primary sandboxed_primary ais_admin plain_ai excluded_primary)
    add_test(NAME admin_unit_${case} COMMAND admin_checks_test ${case})
    set_tests_properties(admin_unit_${case} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

# Install (src/server/install.h, docs/builds.md "Install", models/Install.tla):
#   unit   install_test (install_unit_*): the `processes` answer, the service managers' text (systemctl show, launchctl
#          print), the engine over fakes (a swap under the job; a server outside it drained, its supervisor ended only
#          after, the job started; a drain deferred by work; refusals; a confirm failed and rolled back), the canary
#          (install_unit_canary: a target whose drivers stop an AI rolled back by a swap while the adopted drivers of
#          the build before still run, the target's own drivers asked and never the adopted ones, --force, the
#          drivers file pinned to a build), and the command line's refusals. No real time, files, processes, sockets
#          or network.
#   model  TLC: Install.tla, a reversed witness for each of a forked start, an outside supervisor ended before its
#          server drained, a swap of a server outside the job, an install taken as done without the confirm, a swap
#          under a supervisor from before the swap (the confirm refuses a server serving the target) and a rollback
#          that cannot swap handed over anyway (it cuts work), --interrupt asking a swap, and the job's supervisor of
#          another build kept to start the target (it halts), the canary left out and the canary asking the
#          drivers the server adopted through a swap (a target that stops an AI stays installed), and the confirm
#          reading a driver the target retired at idle as lost (a good build rolled back); and install_walk's
#          traces of the real engine checked against InstallTrace.tla (InstallTraceSet.tla, one TLC run a group of
#          seeds) on every start of the world (seeds 1 to 56), and on every start again with the job's supervisor
#          of another build, with --interrupt, and both (every third
#          seed of 57 to 224), with a target whose drivers stop an AI (225 to 280) and that with --force (every fourth
#          of 449 to 504), with ten faulty engines' walks rejected.
add_executable(install_test install_test.cpp)
target_link_libraries(install_test PRIVATE nexus_install)
target_compile_options(install_test PRIVATE ${warnings})
foreach(group processes tools engine canary command)
    add_test(NAME install_unit_${group} COMMAND install_test ${group})
    set_tests_properties(install_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

# install's canary with real drivers and helpers (src/server/ai_check.h canaryOfBuild through install::Engine): each
# build's Claude driver given that build's own verified helper, held to its own manifest, whichever program installs
# (differs); a target whose helper cannot read Claude's settings rolled back naming the AI (broken); a target whose
# helper is not the one its manifest lists refused, never run, and rolled back saying which (refused); a build before
# whose helper is refused named in the install's output, its AIs "not checked before" (before_refused). Through canaryAt,
# as `nexus-server install` runs it, on a server directory's real files. And a running program's own helper found in
# its build's bin/, from inside Nexus.app too (program_helper). Two builds placed
# in the test's working directory, scripts for the drivers and helpers; no network or outside service.
if(NOT WIN32)
    add_executable(install_canary_functional install_canary_functional.cpp)
    target_link_libraries(install_canary_functional PRIVATE nexus_ai_check)
    target_compile_options(install_canary_functional PRIVATE ${warnings})
    foreach(group differs broken refused before_refused program_helper)
        add_test(NAME install_canary_functional_${group} COMMAND install_canary_functional ${group})
        set_tests_properties(install_canary_functional_${group} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()
endif()

add_executable(install_walk install_walk.cpp)
target_link_libraries(install_walk PRIVATE nexus_install)
target_compile_options(install_walk PRIVATE ${warnings})
add_dependencies(model_checks install_walk install_test)
tlc_test(tlc_install Install Install.cfg pass)
foreach(witness Fork:NeverForks EarlyStop:NeverCutsWork SwapOutside:HealthyInstalls NoConfirm:OkIsConfirmed
        SwapStale:HealthyInstalls RollbackStop:NeverCutsWork KeepUnreader:NeverHalts NoCanary:BrokenNeverKept
        CanaryAdopted:BrokenNeverKept RetiredLost:HealthyInstalls RollbackRestart:NeverCutsWork
        ArchivedLost:HealthyInstalls)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 property)
    string(TOLOWER "${fault}" lower)
    tlc_test(tlc_install_witness_${lower} Install witnesses/WInstall${fault}.cfg invariant PROPERTY ${property})
endforeach()
tlc_test(tlc_install_witness_interruptswaps Install witnesses/WInstallInterruptSwaps.cfg action
         PROPERTY InterruptNeverSwaps)
# The 182 walks run as four checks, each one TLC run over its group's traces (InstallTraceSet.tla; tlc.cmake SEEDS):
# one JVM a group, not one a seed. Each trace is checked as InstallTrace.tla checks one, and a wrong one is named by
# its seed. tlc_install_traces_planted runs twenty good walks and no-confirm's walk of seed 2 among them: it must fail,
# and name that trace.
set(install_seeds_start "")
foreach(seed RANGE 1 56)
    list(APPEND install_seeds_start ${seed})
endforeach()
set(install_seeds_other "")
foreach(seed RANGE 57 224 3)
    list(APPEND install_seeds_other ${seed})
endforeach()
set(install_seeds_stop "")
foreach(seed RANGE 225 280)
    list(APPEND install_seeds_stop ${seed})
endforeach()
set(install_seeds_force "")
foreach(seed RANGE 449 504 4)
    list(APPEND install_seeds_force ${seed})
endforeach()
foreach(group start other stop force)
    tlc_test(tlc_install_traces_${group} InstallTraceSet InstallTraceSet.cfg pass
             SIMPLEWALK install_walk DATA InstallTraceSetData SEEDS ${install_seeds_${group}} STEPS 200)
endforeach()
tlc_test(tlc_install_traces_planted InstallTraceSet InstallTraceSet.cfg deadlock
         SIMPLEWALK install_walk DATA InstallTraceSetData SEEDS 1 2 3 4 5 6 7 8 9 10 2:no-confirm 11 12 13 14 15 16 17
         18 19 20 STEPS 200 PLANTED 2:no-confirm)
# Seed 5 starts outside the job under a supervisor of its own with no work; seed 2 under the job with a target that
# fails the confirm; seed 15 under the job's supervisor from before the swap (seeds 15 to 28); seed 30 under the job
# with a build before that takes no swap and a target that fails the confirm, work running (seeds 29 to 42); seed 61
# outside the job, the job's supervisor of another build; seed 114 under the job with --interrupt, a swap taken; seed
# 225 under the job, a swap taken, the target's drivers stopping an AI; seed 1 under the job, a swap taken, a second
# driver idle at it and retired by the target; seed 954 under the job's supervisor of another build, a swap taken, the
# confirm failing, the swap back's answer lost with work running; seed 1 also has a session archived while the swap
# runs (archived-lost).
foreach(faulty swap-outside:5 early-stop:5 no-confirm:2 swap-stale:15 rollback-stop:30 keep-unreader:61
        interrupt-swaps:114 no-canary:225 canary-adopted:225 retired-lost:1 rollback-restart:954 archived-lost:1)
    string(REPLACE ":" ";" parts "${faulty}")
    list(GET parts 0 fault)
    list(GET parts 1 seed)
    tlc_test(tlc_install_trace_faulty_${fault}_rejected InstallTrace InstallTrace.cfg deadlock
             SIMPLEWALK install_walk DATA InstallTraceData SEED ${seed} STEPS 200 FAULTY ${fault})
endforeach()

# BusRelease.tla (models/BusRelease.tla): the end of a server's bus hooks, each released and waited for before the
# services end (the bus's Redis among them) or the swap's exec. The spec on two hooks and both ends, its reversed
# witnesses (the services ended first, a hook killed while still releasing), and the code's walks (bus_release_walk)
# checked against it, with the two faulty walks (the code until 2026-11-30) rejected.
if(NEXUS_LINK)
    add_executable(bus_release_walk bus_release_walk.cpp)
    target_compile_options(bus_release_walk PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(bus_release_walk PRIVATE nexus_bus)
    add_dependencies(model_checks bus_release_walk)
    tlc_test(tlc_bus_release_spec BusRelease BusRelease.cfg pass)
    tlc_test(tlc_bus_release_witness_services_first WBusReleaseServicesFirst witnesses/WBusReleaseServicesFirst.cfg
             invariant PROPERTY NextClaimsAtOnce)
    tlc_test(tlc_bus_release_witness_kill_early WBusReleaseKillEarly witnesses/WBusReleaseKillEarly.cfg
             invariant PROPERTY NextClaimsAtOnce)
    foreach(seed 1 2 3 4)
        tlc_test(tlc_bus_release_trace_seed_${seed} BusReleaseTrace BusReleaseTrace.cfg pass
                 SIMPLEWALK bus_release_walk DATA BusReleaseTraceData SEED ${seed} STEPS 1)
    endforeach()
    tlc_test(tlc_bus_release_trace_faulty_services_first_rejected BusReleaseTrace BusReleaseTrace.cfg deadlock
             SIMPLEWALK bus_release_walk DATA BusReleaseTraceData SEED 2 STEPS 1 FAULTY services-first)
    tlc_test(tlc_bus_release_trace_faulty_kill_early_rejected BusReleaseTrace BusReleaseTrace.cfg deadlock
             SIMPLEWALK bus_release_walk DATA BusReleaseTraceData SEED 2 STEPS 1 FAULTY kill-early)
endif()

# BusRelay.tla (models/BusRelay.tla): a Nexus AI's send to an AI outside Nexus, sent on the message bus by the server
# (server/bus_relay.h). The spec on two nonces, its reversed witnesses (a nonce sent again, a receipt before nova-bus
# took the message, a swap while a send runs, a send not noted in the store), the code's walks (bus_relay_walk) checked
# against it, and its three faulty walks rejected. The unit tests (bus_relay_test) run the relay in memory with a fake
# nova-bus that records its words; the hub's side is durable_unit_native_bus_outside, the drivers' swap_unit_drivers_relay.
if(NOT WIN32)
    add_executable(bus_relay_walk bus_relay_walk.cpp)
    target_compile_options(bus_relay_walk PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(bus_relay_walk PRIVATE nexus_drivers)
    add_dependencies(model_checks bus_relay_walk)
    tlc_test(tlc_bus_relay_spec BusRelay BusRelay.cfg pass)
    tlc_test(tlc_bus_relay_witness_rerun WBusRelayRerun witnesses/WBusRelayRerun.cfg invariant PROPERTY NeverTwice)
    tlc_test(tlc_bus_relay_witness_early WBusRelayEarly witnesses/WBusRelayEarly.cfg invariant PROPERTY NoFalseReceipt)
    tlc_test(tlc_bus_relay_witness_no_note WBusRelayNoNote witnesses/WBusRelayNoNote.cfg invariant PROPERTY NeverTwice)
    tlc_test(tlc_bus_relay_witness_swap_running WBusRelaySwapRunning witnesses/WBusRelaySwapRunning.cfg liveness)
    foreach(seed 1 2 3 4)
        tlc_test(tlc_bus_relay_trace_seed_${seed} BusRelayTrace BusRelayTrace.cfg pass
                 SIMPLEWALK bus_relay_walk DATA BusRelayTraceData SEED ${seed} STEPS 80)
    endforeach()
    foreach(fault rerun early swap-running)
        tlc_test(tlc_bus_relay_trace_faulty_${fault}_rejected BusRelayTrace BusRelayTrace.cfg deadlock
                 SIMPLEWALK bus_relay_walk DATA BusRelayTraceData SEED 1 STEPS 20 FAULTY ${fault})
    endforeach()
    add_executable(bus_relay_test bus_relay_test.cpp)
    target_compile_options(bus_relay_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(bus_relay_test PRIVATE nexus_drivers)
    foreach(group words answers refusals outcome names)
        add_test(NAME bus_relay_unit_${group} COMMAND bus_relay_test ${group})
        set_tests_properties(bus_relay_unit_${group} PROPERTIES LABELS unit)
    endforeach()
endif()

# The house (src/server/house.h, docs/house.md): the rough edges the AIs report, told back once a build holding the
# fix serves, and the rounds of the three questions. house_test runs it over a disk in memory with every time an
# argument (`commands` writes under its own working directory); the rough edge's life is models/RoughEdge.tla, with its
# reversed witnesses and the walk (house_walk) checked against it.
if(NOT WIN32)
    add_executable(house_test house_test.cpp)
    target_compile_options(house_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(house_test PRIVATE nexus_house)
    foreach(group records edges fixed asked plain source commands moved)
        add_test(NAME house_unit_${group} COMMAND house_test ${group})
        set_tests_properties(house_unit_${group} PROPERTIES LABELS unit)
    endforeach()
    # What reaches an AI (sync::Hub::receiveHouse): a tell under its own ID, once, and a refusal naming its true cause.
    add_executable(house_delivery_test house_delivery_test.cpp)
    target_compile_options(house_delivery_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(house_delivery_test PRIVATE nexus_durable nexus_house)
    foreach(group delivered once refused)
        add_test(NAME house_delivery_unit_${group} COMMAND house_delivery_test ${group})
        set_tests_properties(house_delivery_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
    add_executable(house_walk house_walk.cpp)
    target_compile_options(house_walk PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(house_walk PRIVATE nexus_house)
    add_dependencies(model_checks house_walk)
    tlc_test(tlc_rough_edge_spec RoughEdge RoughEdge.cfg pass)
    tlc_test(tlc_rough_edge_witness_early WRoughEdgeEarly witnesses/WRoughEdgeEarly.cfg invariant PROPERTY NeverLost)
    tlc_test(tlc_rough_edge_witness_wrong_build WRoughEdgeWrongBuild witnesses/WRoughEdgeWrongBuild.cfg invariant PROPERTY ToldOnlyIfFixed)
    tlc_test(tlc_rough_edge_witness_twice WRoughEdgeTwice witnesses/WRoughEdgeTwice.cfg invariant PROPERTY TellOnce)
    tlc_test(tlc_rough_edge_witness_never_told WRoughEdgeNeverTold witnesses/WRoughEdgeNeverTold.cfg liveness)
    foreach(seed 1 2 3 4)
        tlc_test(tlc_rough_edge_trace_seed_${seed} RoughEdgeTrace RoughEdgeTrace.cfg pass
                 SIMPLEWALK house_walk DATA RoughEdgeTraceData SEED ${seed} STEPS 60)
    endforeach()
    foreach(fault early wrongbuild twice)
        tlc_test(tlc_rough_edge_trace_faulty_${fault}_rejected RoughEdgeTrace RoughEdgeTrace.cfg deadlock
                 SIMPLEWALK house_walk DATA RoughEdgeTraceData SEED 1 STEPS 20 FAULTY ${fault})
    endforeach()
endif()

# Setup, the first install from a build tree (src/server/setup.h, docs/setup.md):
#   unit        setup_test: the record, the drivers file the server reads (the Claude driver with --claude, the
#               person's own), the Claude setup accepts (it runs, Claude Code 2.1.322 or newer), ctest's summary (a
#               failure or no test run is never a pass) and its -j (the cores allowed), the build tree's refusals,
#               the command line, WSL1 refused before any step, macOS outside the desktop session refused before any
#               step (launchctl faked); KDE's
#               hotkey (setup_unit_kde) against a fake kglobalaccel and a fake HOME in its working directory: KWin's
#               walk loses Alt-` and Alt-~ only, Nexus gets Alt-`, the printed undo puts it all back, a second run
#               changes nothing; the installing AI admin by default (primary-admin), sandboxed with --sandboxed, an AI
#               added later sandboxed, and ais.json never written by the choice (setup_unit_admin); the confirm
#               (setup_unit_confirm) never takes a server still draining at its deadline as serving; a file setup
#               cannot finish (fchmod or fsync failing, faked) closed and its .setup-tmp removed (setup_unit_write). No
#               time, processes or sockets, and no file outside the working directory.
#   functional  setup_functional_first: in a directory of its own with HOME inside it, a build tree made around a copy of
#               the real program, with ctest, npm, uv and `claude --version` faked and the login item's registration
#               faked (the fake starts the supervisor, as the service manager would): tested, placed, configured
#               (the driver's packages without the optional bundled Claude, the drivers file naming the person's claude),
#               SERVING; a Claude older than measured is refused as missing, before anything is done; a second run
#               changes no file and runs nothing; a dry run says nothing to do; a directory holding a server setup did
#               not make is refused, pointing to install, and left as it was; a login item of that name loaded from
#               another file is refused before anything is done; not a build tree is refused.
#               setup_functional_macwindow: the Mac window's login item, registered after the server's (a window's
#               that does not load leaves the server serving), and a dry run says both.
#               setup_functional_docs: every command in docs/setup.md's shell blocks exists: nexus's verbs run (setup
#               as a dry run, the rest against an empty directory: never a usage error) and every other command is a
#               prerequisite the page names.
#               setup_functional_wsl: setup inside WSL with no systemd, the Windows programs faked: no login item for the
#               server (started from the session), the relay's link, the window found through wslpath, put in the Run key
#               and started; without --window nothing is done; a second run adds and starts nothing.
#               setup_functional_mock: setup with --harness mock --auto-sign-in, then a client over the real link: the
#               primary Mock AI signs in through the real sign-in path and answers; a second Mock AI on a second Mock
#               account (mock2@localhost) signs in (the window opening the page the flow hands it) and answers in its
#               own session, each reply naming its AI. setup_functional_mock_unattended: the same with nothing opening
#               the page, the helper signing in by itself (--auto's fallback).
add_executable(setup_test setup_test.cpp)
target_link_libraries(setup_test PRIVATE nexus_setup nexus_supervisor)
target_compile_options(setup_test PRIVATE ${warnings})
foreach(group record drivers claude ctest tree usage name wsl1 desktop kde fetch admin confirm write)
    add_test(NAME setup_unit_${group} COMMAND setup_test ${group})
    set_tests_properties(setup_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
if(NEXUS_LINK AND NOT WIN32 AND TARGET nexus)
    add_executable(setup_functional setup_functional.cpp)
    target_link_libraries(setup_functional PRIVATE nexus_setup)
    target_compile_options(setup_functional PRIVATE ${warnings})
    add_dependencies(setup_functional nexus)
    add_test(NAME setup_functional_first COMMAND setup_functional first $<TARGET_FILE:nexus>
             ${CMAKE_CURRENT_BINARY_DIR}/setup-first)
    set_tests_properties(setup_functional_first PROPERTIES LABELS functional TIMEOUT 120)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # The Linux window's part of setup (its unit and GNOME's shortcut), with the service manager and gsettings faked.
        add_test(NAME setup_functional_window COMMAND setup_functional window $<TARGET_FILE:nexus>
                 ${CMAKE_CURRENT_BINARY_DIR}/setup-window)
        set_tests_properties(setup_functional_window PROPERTIES LABELS functional TIMEOUT 120)
    endif()
    if(APPLE)
        # The Mac window's login item: registered after the server's, said by a dry run, launchctl faked.
        add_test(NAME setup_functional_macwindow COMMAND setup_functional macwindow $<TARGET_FILE:nexus>
                 ${CMAKE_CURRENT_BINARY_DIR}/setup-macwindow)
        set_tests_properties(setup_functional_macwindow PROPERTIES LABELS functional TIMEOUT 120)
    endif()
    add_test(NAME setup_functional_docs COMMAND setup_functional docs $<TARGET_FILE:nexus>
             ${PROJECT_SOURCE_DIR}/docs/setup.md ${CMAKE_CURRENT_BINARY_DIR}/setup-docs)
    set_tests_properties(setup_functional_docs PROPERTIES LABELS functional TIMEOUT 60)
    # The Mock provider end to end: setup, sign-in through the real path, two Mock AIs each answering (mock_link: a
    # client over the real link on loopback).
    target_link_libraries(setup_functional PRIVATE nexus_mock_link)
    target_include_directories(setup_functional PRIVATE ${CMAKE_SOURCE_DIR}/tests/mock)
    add_test(NAME setup_functional_mock COMMAND setup_functional mock $<TARGET_FILE:nexus> ${CMAKE_CURRENT_BINARY_DIR}/setup-mock)
    set_tests_properties(setup_functional_mock PROPERTIES LABELS functional TIMEOUT 120)
    # The same with nothing fetching the sign-in page (an unattended run): the helper signs in by itself after
    # kMockAutoMs (3 s), which setup_functional_mock's window, opening the page, never waits for.
    add_test(NAME setup_functional_mock_unattended COMMAND setup_functional mock_unattended $<TARGET_FILE:nexus>
             ${CMAKE_CURRENT_BINARY_DIR}/setup-mock-unattended)
    set_tests_properties(setup_functional_mock_unattended PROPERTIES LABELS functional TIMEOUT 120)
    if(NOT APPLE)   # setup inside WSL is the Linux program's
        add_test(NAME setup_functional_wsl COMMAND setup_functional wsl $<TARGET_FILE:nexus> ${CMAKE_CURRENT_BINARY_DIR}/setup-wsl)
        set_tests_properties(setup_functional_wsl PROPERTIES LABELS functional TIMEOUT 120)
    endif()
endif()

# Driver jobs (src/server/driver_jobs.h, docs/continuity.md, models/DriverEnd.tla): every process a driver started
# ends with it (the tree followed by parent id, an orphan kept, SIGTERM then SIGKILL after the grace), the session
# told, and background work shown working and holding the quiet point. Over a fake process table: no processes.
add_executable(driver_jobs_test driver_jobs_test.cpp)
target_link_libraries(driver_jobs_test PRIVATE nexus_drivers nexus_durable)
target_compile_options(driver_jobs_test PRIVATE ${warnings})
# Its working directory holds the memory test's directories (memoryIsTheSameAcrossRestarts), and nothing outside it.
set(driver_jobs_unit_dir "${CMAKE_CURRENT_BINARY_DIR}/unit_driver_jobs")
file(MAKE_DIRECTORY "${driver_jobs_unit_dir}")
add_test(NAME drivers_unit_jobs COMMAND driver_jobs_test WORKING_DIRECTORY "${driver_jobs_unit_dir}")
set_tests_properties(drivers_unit_jobs PROPERTIES LABELS unit TIMEOUT 30)
# Notes (docs/notes.md): wakes delivered once, at a turn boundary, after restarts; the board's posts, files and
# atomic take. Time is an argument; drivers a fake host's; files only under its working directory.
add_executable(notes_test notes_test.cpp)
target_link_libraries(notes_test PRIVATE nexus_drivers nexus_durable)
target_compile_options(notes_test PRIVATE ${warnings})
set(notes_unit_dir "${CMAKE_CURRENT_BINARY_DIR}/unit_notes")
file(MAKE_DIRECTORY "${notes_unit_dir}")
add_test(NAME server_unit_notes COMMAND notes_test WORKING_DIRECTORY "${notes_unit_dir}")
set_tests_properties(server_unit_notes PROPERTIES LABELS unit TIMEOUT 30)
if(UNIX AND NOT CMAKE_CROSSCOMPILING AND Python3_Interpreter_FOUND AND Python3_VERSION VERSION_GREATER_EQUAL 3.11)
    add_test(NAME server_functional_throttle_roundtrip COMMAND ${Python3_EXECUTABLE} -I
        ${CMAKE_CURRENT_SOURCE_DIR}/throttle_roundtrip.py $<TARGET_FILE:notes_test>)
    set_tests_properties(server_functional_throttle_roundtrip PROPERTIES LABELS functional TIMEOUT 60)
endif()
# The same with real processes, on Linux (setsid): a driver's two background jobs in sessions of their own, one
# ignoring SIGTERM, orphaned when the driver quits, ended by the server's stop.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(driver_jobs_functional driver_jobs_functional.cpp)
    target_link_libraries(driver_jobs_functional PRIVATE nexus_drivers nexus_durable)
    target_compile_options(driver_jobs_functional PRIVATE ${warnings})
    set(driver_jobs_dir "${CMAKE_CURRENT_BINARY_DIR}/functional_driver_jobs")
    file(MAKE_DIRECTORY "${driver_jobs_dir}")
    add_test(NAME drivers_functional_jobs_end COMMAND driver_jobs_functional WORKING_DIRECTORY "${driver_jobs_dir}")
    set_tests_properties(drivers_functional_jobs_end PROPERTIES LABELS functional TIMEOUT 60)
endif()

# The end of a driver and everything it started, and the quiet point's view of its background work
# (models/DriverEnd.tla): the model, three reversed witnesses, and driver_end_walk's traces of the server's own code
# (driver_jobs.h track, planEnd, holdsWork; drain.h drainVerdict) checked against DriverEndTrace.tla, with the
# three faulty walks (the end of the driver's group only; a quiet point blind to background tasks; the whole tree ended,
# an install the AI ran with it) rejected (a deadlock).
add_executable(driver_end_walk driver_end_walk.cpp)
target_link_libraries(driver_end_walk PRIVATE nexus_handover nexus_supervisor)
target_compile_options(driver_end_walk PRIVATE ${warnings})
add_dependencies(model_checks driver_end_walk)
tlc_test(tlc_driver_end DriverEnd DriverEnd.cfg pass)
tlc_test(tlc_driver_end_witness_group_only DriverEnd witnesses/WDriverEndGroupOnly.cfg invariant PROPERTY NoGhost)
tlc_test(tlc_driver_end_witness_quiet DriverEnd witnesses/WDriverEndQuiet.cfg invariant PROPERTY QuietMeansNoJobs)
tlc_test(tlc_driver_end_witness_whole_tree DriverEnd witnesses/WDriverEndWholeTree.cfg invariant PROPERTY Spared)
tlc_test(tlc_driver_end_witness_first_sight DriverEnd witnesses/WDriverEndFirstSight.cfg invariant PROPERTY NoGhost)
foreach(seed 1 2 3 4 5 6)
    tlc_test(tlc_driver_end_trace_seed_${seed} DriverEndTrace DriverEndTrace.cfg pass
             SIMPLEWALK driver_end_walk DATA DriverEndTraceData SEED ${seed} STEPS 1000)
endforeach()
# Seed 1 is the first whose faulty walk leaves the model (every fault).
foreach(fault group quiet whole first-sight)
    tlc_test(tlc_driver_end_trace_faulty_${fault}_rejected DriverEndTrace DriverEndTrace.cfg deadlock
             SIMPLEWALK driver_end_walk DATA DriverEndTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# The credential choice (policy/rules/server/credentials.star through src/server/credentials.h): which GitHub login
# and ssh key each AI's call runs on, from nexus-config/credentials.json, a default and a per-AI override, the grants,
# loud refusals, show and the log line (unit: the packaged rules in this process, no files); the owner-only read of
# the file on the real filesystem (functional, in a directory of its own).
add_executable(credentials_test credentials_test.cpp)
target_link_libraries(credentials_test PRIVATE nexus_credentials)
target_compile_options(credentials_test PRIVATE ${warnings})
target_include_directories(credentials_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(credentials_test PRIVATE prax::json)
# The shared refusal cases (tests/policy/refusal_cases.json): credentials.star's answers, through the server's call.
target_compile_definitions(credentials_test PRIVATE NEXUS_REFUSAL_CASES="${CMAKE_SOURCE_DIR}/tests/policy/refusal_cases.json")
add_test(NAME server_unit_credentials COMMAND credentials_test)
set_tests_properties(server_unit_credentials PROPERTIES LABELS unit TIMEOUT 30)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/credentials_work)
add_test(NAME server_functional_credentials_file COMMAND credentials_test file
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/credentials_work)
set_tests_properties(server_functional_credentials_file PROPERTIES LABELS functional TIMEOUT 30)
add_executable(credentials_walk credentials_walk.cpp)
target_link_libraries(credentials_walk PRIVATE nexus_credentials)
target_compile_options(credentials_walk PRIVATE ${warnings})
# The walk's policy bundle: the packaged rules with a config.json naming the model's second git host.
target_compile_definitions(credentials_walk PRIVATE NEXUS_POLICY_RULES="${CMAKE_SOURCE_DIR}/policy/rules")
add_dependencies(model_checks credentials_test credentials_walk)

# Server-brokered minimal Mox email tool (src/server/mail_call.h, roadmap t-v1-mail-min).
add_executable(mail_call_test mail_call_test.cpp)
target_link_libraries(mail_call_test PRIVATE nexus_mail_call)
target_compile_options(mail_call_test PRIVATE ${warnings})
add_test(NAME server_unit_mail_call COMMAND mail_call_test)
set_tests_properties(server_unit_mail_call PROPERTIES LABELS unit TIMEOUT 30)
if(NOT WIN32)
    add_test(NAME server_functional_mail_call COMMAND mail_call_test functional)
    set_tests_properties(server_functional_mail_call PROPERTIES LABELS functional TIMEOUT 60)
endif()

# Its model (models/Credentials.tla): the decision per commit, for an AI and for the admin; a reversed witness each
# for a server that falls back to the person's own login (the server before this model), takes the default before
# the AI's own, takes another AI's login, runs a call with no grant, and takes an ssh identity whatever its hosts;
# and the binding, credentials_walk over the packaged rules, each seed's trace a behaviour of the spec and each fault
# planted in the walk rejected. git-connect's hosts (CredentialsGit.cfg: two AIs, the closed list and a host that is
# on none): a reversed witness each for a server that reaches a host that is not on the list, falls back to the
# default's identity toward a second git host, takes another AI's there, and uses an identity toward a host it is
# not for.
tlc_test(tlc_credentials Credentials Credentials.cfg pass)
tlc_test(tlc_credentials_admin Credentials CredentialsAdmin.cfg pass)
tlc_test(tlc_credentials_git Credentials CredentialsGit.cfg pass)
tlc_test(tlc_credentials_witness_git_any_host WCredGitAnyHost WCredGitAnyHost.cfg invariant PROPERTY GitHostClosed)
tlc_test(tlc_credentials_witness_git_default WCredGitDefault WCredGitDefault.cfg invariant PROPERTY GitOwnOnly)
tlc_test(tlc_credentials_witness_git_other_ai WCredGitOtherAI WCredGitOtherAI.cfg invariant PROPERTY GitOwnOnly)
tlc_test(tlc_credentials_witness_git_any_ident WCredGitAnyIdent WCredGitAnyIdent.cfg invariant PROPERTY GitIdentForHost)
tlc_test(tlc_credentials_witness_personal WCredPersonal WCredPersonal.cfg invariant PROPERTY NeverPersonal)
tlc_test(tlc_credentials_witness_default_first WCredDefaultFirst WCredDefaultFirst.cfg invariant PROPERTY OwnThenDefault)
tlc_test(tlc_credentials_witness_other_ai WCredOtherAI WCredOtherAI.cfg invariant PROPERTY OwnThenDefault)
tlc_test(tlc_credentials_witness_no_grant WCredNoGrant WCredNoGrant.cfg invariant PROPERTY GrantKept)
tlc_test(tlc_credentials_witness_any_ident WCredAnyIdent WCredAnyIdent.cfg invariant PROPERTY IdentForHost)
foreach(seed 1 2 3)
    tlc_test(tlc_credentials_trace_seed_${seed} CredentialsTrace CredentialsTrace.cfg pass
             SIMPLEWALK credentials_walk DATA CredentialsTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault personal default-first no-grant git-default git-any-host)
    string(REPLACE "-" "_" name "${fault}")
    tlc_test(tlc_credentials_trace_faulty_${name}_rejected CredentialsTrace CredentialsTrace.cfg invariant
             PROPERTY TraceMatches SIMPLEWALK credentials_walk DATA CredentialsTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()
# The live git route (models/GitRoutes.tla): what the launcher gives a walled AI's driver from git_hosts (the home's
# route and the extra routes, policy/nexus_policy.py git_host_flags) and what each driver's grant reaches; a reversed
# witness each for a grant that takes any repository on a routed host, an owner/* that takes any owner, another AI's
# alias, a list that does not read still routed, a host the walled side names taken on trust, and the home's route
# widened by the list. The binding: tests/policy/git_routes_walk.py over the launcher and both drivers' grants (the
# Claude driver's from its build), each seed's trace a behaviour of the spec and each fault planted in the walk
# rejected.
tlc_test(tlc_git_routes GitRoutes GitRoutes.cfg pass)
foreach(witness AnyRepo:RouteListed AnyOwner:RouteListed OtherAlias:RouteOwnAlias
        MalformedFallback:RouteNeedsReadableList AnyHost:RouteHostClosed HomeTakesList:HomeUnchanged)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 which)
    list(GET parts 1 property)
    string(TOLOWER "${which}" lower)
    tlc_test(tlc_git_routes_witness_${lower} GitRoutes witnesses/WGitRoutes${which}.cfg invariant PROPERTY ${property})
endforeach()
foreach(seed 1 2 3)
    tlc_test(tlc_git_routes_trace_seed_${seed} GitRoutesTrace GitRoutesTrace.cfg pass PYWALK
             PYSCRIPT tests/policy/git_routes_walk.py DATA GitRoutesTraceData SEED ${seed} STEPS 400)
endforeach()
foreach(fault any-repo any-owner other-alias fallback any-host)
    string(REPLACE "-" "_" name "${fault}")
    tlc_test(tlc_git_routes_trace_faulty_${name}_rejected GitRoutesTrace GitRoutesTrace.cfg invariant PROPERTY TraceMatches
             PYWALK PYSCRIPT tests/policy/git_routes_walk.py DATA GitRoutesTraceData SEED 1 STEPS 400 FAULTY ${fault})
endforeach()
# nexus_ssh and git-connect's primitives (server/ssh_call.h) and the fleet as the server reads it (server/fleet_read.h),
# with the shipped server policy's ssh_target and fleet (policy/rules/server/fleet.star) on a made-up inventory and
# tailnet. Unit groups run no process and open no socket; ssh_here_shell runs the ssh_here command under /bin/sh in its
# own working directory, with no ssh and no network.
if(NOT WIN32)
    add_executable(ssh_call_test ssh_call_test.cpp)
    target_compile_options(ssh_call_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(ssh_call_test PRIVATE nexus_ssh_call)
    foreach(group request target plan never_login_ssh ssh_here_text git fleet_parse policy_ssh_target policy_fleet)
        add_test(NAME ssh_call_unit_${group} COMMAND ssh_call_test ${group})
        set_tests_properties(ssh_call_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ssh_here_shell)
    add_test(NAME ssh_call_functional_ssh_here_shell COMMAND ssh_call_test ssh_here_shell
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/ssh_here_shell)
    set_tests_properties(ssh_call_functional_ssh_here_shell PROPERTIES LABELS functional TIMEOUT 30)
endif()
# git-connect toward a second git host (docs/policy.md "Git hosts"): the closed list of git hosts
# (policy/rules/server/git_hosts.star) through the server's own calls, the AI's own identity for a host
# (credentials.star's "git"), and the plan for a target of the list. Logic only: no process, socket, clock or network;
# each group writes its policy bundle (the packaged rules with a config.json naming the second host) in its own working
# directory. The remotes and the refused lists are tests/policy/git_host_cases.json, which policy/test_policy.py
# answers for the launcher too.
if(NOT WIN32)
    add_executable(git_hosts_test git_hosts_test.cpp)
    target_compile_options(git_hosts_test PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(git_hosts_test PRIVATE nexus_ssh_call nexus_github_call nexus_credentials prax::json)
    target_compile_definitions(git_hosts_test PRIVATE
        NEXUS_GIT_HOST_CASES="${CMAKE_SOURCE_DIR}/tests/policy/git_host_cases.json"
        NEXUS_POLICY_RULES="${CMAKE_SOURCE_DIR}/policy/rules")
    foreach(group plan remotes by_host bad_lists identity whole)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/git_hosts_work/${group})
        add_test(NAME server_unit_git_hosts_${group} COMMAND git_hosts_test ${group}
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/git_hosts_work/${group})
        set_tests_properties(server_unit_git_hosts_${group} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
endif()
# nexus_github in the server (src/server/github_call.h over policy/rules/server/github.star): every allow and refuse
# case of the rpc broker's tests, the repository and write flag each call reaches, the release tool, git operations,
# the floor, and the command (the token from nova-secrets by name, an empty GH_CONFIG_DIR, no inherited GH_* or
# GITHUB_*). Pure logic: no processes, files, sockets, network or clock.
add_executable(github_call_test github_call_test.cpp)
target_link_libraries(github_call_test PRIVATE nexus_github_call)
target_compile_options(github_call_test PRIVATE ${warnings})
add_test(NAME server_unit_github_call COMMAND github_call_test)
set_tests_properties(server_unit_github_call PROPERTIES LABELS unit TIMEOUT 30)

# nexus_discord in the server (src/server/discord_call.h): validation, cross-AI credential refusal, command construction,
# and offline loopback HTTP REST v10 execution.
add_executable(discord_call_test discord_call_test.cpp)
target_link_libraries(discord_call_test PRIVATE nexus_discord_call prax::json)
target_compile_options(discord_call_test PRIVATE ${warnings})
add_test(NAME server_unit_discord_call COMMAND discord_call_test unit)
set_tests_properties(server_unit_discord_call PROPERTIES LABELS unit TIMEOUT 30)
if(NOT WIN32)
    add_test(NAME server_functional_discord_loopback COMMAND discord_call_test loopback)
    set_tests_properties(server_functional_discord_loopback PROPERTIES LABELS functional TIMEOUT 45)
endif()

# nexus_bsky in the server (src/server/bsky_call.h over policy/rules/server/credentials.star, roadmap t-v1-bsky-min):
# pure unit validation, cross-AI refusal, credential resolution, and loopback HTTP functional test of all 5 verbs.
add_executable(bsky_call_test bsky_call_test.cpp)
target_link_libraries(bsky_call_test PRIVATE nexus_bsky_call)
target_compile_options(bsky_call_test PRIVATE ${warnings})
add_test(NAME server_unit_bsky_call COMMAND bsky_call_test unit)
set_tests_properties(server_unit_bsky_call PROPERTIES LABELS unit TIMEOUT 30)
if(NOT WIN32)
    add_test(NAME server_functional_bsky_call COMMAND bsky_call_test functional)
    set_tests_properties(server_functional_bsky_call PROPERTIES LABELS functional TIMEOUT 30)
endif()

# One home (src/server/one_home.h, docs/one-home.md): the plan `nexus-server home` follows through a fake disk (unit),
# and `home make`, `moved` and `plan` on a real disk in the test's own directory, with git on a local repository
# (functional: no network).
add_executable(one_home_test one_home_test.cpp ${PROJECT_SOURCE_DIR}/src/server/one_home_command.cpp)
target_link_libraries(one_home_test PRIVATE nexus_one_home nexus_config_repo)
target_compile_options(one_home_test PRIVATE ${warnings})
add_test(NAME server_unit_one_home COMMAND one_home_test unit)
set_tests_properties(server_unit_one_home PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME server_functional_one_home COMMAND one_home_test functional)
set_tests_properties(server_functional_one_home PROPERTIES LABELS functional TIMEOUT 120)

# Wakes and the board's take (models/Notes.tla): the model, four reversed witnesses, and notes_walk's traces of the
# server's own code (sync/notes.h) checked against NotesTrace.tla, with each faulty walk (a wake into an open turn,
# one delivered again after a crash, one kept in memory only, a take that checks and marks in two steps) rejected.
add_executable(notes_walk notes_walk.cpp)
target_link_libraries(notes_walk PRIVATE nexus_sync)
target_compile_options(notes_walk PRIVATE ${warnings})
add_dependencies(model_checks notes_walk)
tlc_test(tlc_notes Notes Notes.cfg pass)
tlc_test(tlc_notes_witness_mid_turn Notes witnesses/WNotesMidTurn.cfg invariant PROPERTY NoMidTurn)
tlc_test(tlc_notes_witness_fires_twice Notes witnesses/WNotesFiresTwice.cfg invariant PROPERTY FiresOnce)
tlc_test(tlc_notes_witness_lost Notes witnesses/WNotesLost.cfg invariant PROPERTY Survives)
tlc_test(tlc_notes_witness_double_take Notes witnesses/WNotesDoubleTake.cfg invariant PROPERTY OneTaker)
tlc_test(tlc_notes_witness_take_needs_turn Notes witnesses/WNotesTakeNeedsTurn.cfg invariant PROPERTY IdleAsksAnswered)
foreach(seed 1 2 3 4 5 6)
    tlc_test(tlc_notes_trace_seed_${seed} NotesTrace NotesTrace.cfg pass
             SIMPLEWALK notes_walk DATA NotesTraceData SEED ${seed} STEPS 300)
endforeach()
# Each fault at the first seed whose walk shows it (fires_twice needs a crash between a delivery and the notes' write).
foreach(fault_seed mid_turn:1 fires_twice:2 lost:1 double_take:1)
    string(REPLACE ":" ";" fs ${fault_seed})
    list(GET fs 0 fault)
    list(GET fs 1 seed)
    tlc_test(tlc_notes_trace_faulty_${fault}_rejected NotesTrace NotesTrace.cfg deadlock
             SIMPLEWALK notes_walk DATA NotesTraceData SEED ${seed} STEPS 300 FAULTY ${fault})
endforeach()
# Timers, wakes that repeat (models/RepeatWakes.tla): the model, eight reversed witnesses, and notes_walk's traces of
# the server's own timer code (sync/notes.h: the schedule, the cadence, each delivery's receipt, the move on, the store)
# checked against RepeatWakesTrace.tla, with each faulty walk rejected.
tlc_test(tlc_repeat_wakes RepeatWakes RepeatWakes.cfg pass)
tlc_test(tlc_repeat_wakes_large RepeatWakes RepeatWakesLarge.cfg pass NIGHTLY WORKERS 4)
foreach(witness MidTurn:NoMidTurn FiresTwice:FiresOnce Burst:NoBurst Drift:OnCadence Once:Survives
        IdReceipt:DoneOnlyIfDelivered Stack:OnePerKey CancelMemory:CancelFinal)
    string(REPLACE ":" ";" wp ${witness})
    list(GET wp 0 w)
    list(GET wp 1 property)
    string(TOLOWER ${w} lower)
    tlc_test(tlc_repeat_wakes_witness_${lower} RepeatWakes witnesses/WRepeatWakes${w}.cfg invariant PROPERTY ${property})
endforeach()
foreach(seed 1 2 3 4 5 6)
    tlc_test(tlc_repeat_wakes_trace_seed_${seed} RepeatWakesTrace RepeatWakesTrace.cfg pass
             SIMPLEWALK notes_walk DATA RepeatWakesTraceData SEED ${seed} STEPS 300)
endforeach()
foreach(fault mid_turn fires_twice burst drift once id_receipt stack cancel_memory)
    tlc_test(tlc_repeat_wakes_trace_faulty_${fault}_rejected RepeatWakesTrace RepeatWakesTrace.cfg deadlock
             SIMPLEWALK notes_walk DATA RepeatWakesTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# nexus keeps house (src/server/housekeeping.h, docs/housekeeping.md): each rule, every "never" planted and shown to
# survive, the judgement made again at the removal, dry runs, the timer and the pressure trigger, and the real Fs on
# files in the test's own directory. Unit: time is an argument, no sockets, no network. Its walk and TLC checks are in
# tests/model (models/Housekeeping.tla).
add_executable(housekeeping_test housekeeping_test.cpp)
target_link_libraries(housekeeping_test PRIVATE nexus_housekeeping nexus_policy)
target_compile_options(housekeeping_test PRIVATE ${warnings})
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/housekeeping-test")
foreach(group rules never recheck dry schedule args floor posix policy)
    add_test(NAME server_unit_housekeeping_${group} COMMAND housekeeping_test ${group}
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/housekeeping-test")
    set_tests_properties(server_unit_housekeeping_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
# No housekeeping run outlives what started it (Server::houseEnd, housekeeping_posix.cpp watchParent,
# models/Housekeeping.tla NoRunWithoutServer): a run whose parent exits ends itself, and a run the server started is
# reaped by the server's stop. Functional: real processes, a real server, the test build's hold seam.
if(TARGET nexus-server-seams)
    add_executable(house_run_bound house_run_bound.cpp)
    target_compile_options(house_run_bound PRIVATE ${warnings})
    add_dependencies(house_run_bound nexus-server-seams)
    string(MD5 house_bound_hash "${CMAKE_BINARY_DIR}")
    string(SUBSTRING "${house_bound_hash}" 0 10 house_bound_hash)
    add_test(NAME house_run_bound_functional COMMAND house_run_bound $<TARGET_FILE:nexus-server-seams>
        /tmp/nexus-house-bound-${house_bound_hash})
    set_tests_properties(house_run_bound_functional PROPERTIES LABELS functional TIMEOUT 60 NEXUS_NEEDS nexus-server)
endif()

# Keeping each harness up to date (src/server/harness_update.h, docs/harness-updates.md, models/HarnessUpdate.tla):
#   unit   harness_update_test (harness_update_unit_*): versions read and compared, the book (a check at most once an
#          interval, a too-old start checked once a version, the policy's pins, a harness held after a refusal, a
#          ceiling, a failed check), the steps over a fake machine (a fake updater per harness flipping links or
#          replacing a file in memory, a fake canary: kept, rolled back, a plain file put back, a refused version or one
#          past the ceiling sent back, nothing kept so nothing installed, going back that fails, a stop in the middle
#          recovered), the book's text, and the program a harness's drivers run. No real time, processes, files,
#          sockets or network; no vendor is asked and no updater runs.
#   functional  harness_update_functional: the real ports (links, copies kept and put back) on files under the test's
#          working directory, with fake updaters that are small scripts written there.
#   model  TLC: HarnessUpdate.tla on four configurations, a reversed witness for each of an update during a turn, a
#          version that breaks an AI kept, a refused version retried (with a check and without), checks more often
#          than the interval, a start on the version under trial, and a version past the ceiling; and
#          harness_update_walk's traces of the real engine and steps checked against HarnessUpdateTrace.tla, with the
#          faulty engines' walks rejected.
if(TARGET nexus_harness_update)
    add_executable(harness_update_test harness_update_test.cpp)
    target_link_libraries(harness_update_test PRIVATE nexus_harness_update nexus_store)
    target_compile_options(harness_update_test PRIVATE ${warnings})
    foreach(group versions engine steps text program)
        add_test(NAME harness_update_unit_${group} COMMAND harness_update_test ${group})
        set_tests_properties(harness_update_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
    endforeach()
    if(TARGET nexus_harness_update_posix)
        add_executable(harness_update_functional harness_update_functional.cpp)
        target_link_libraries(harness_update_functional PRIVATE nexus_harness_update_posix)
        target_compile_options(harness_update_functional PRIVATE ${warnings})
        add_test(NAME harness_update_functional COMMAND harness_update_functional)
        set_tests_properties(harness_update_functional PROPERTIES LABELS functional TIMEOUT 60)
    endif()
    add_executable(harness_update_walk harness_update_walk.cpp)
    target_link_libraries(harness_update_walk PRIVATE nexus_harness_update)
    target_compile_options(harness_update_walk PRIVATE ${warnings})
    add_dependencies(model_checks harness_update_walk)
    foreach(cfg HarnessUpdate HarnessUpdateLatest HarnessUpdateCeiling HarnessUpdatePinned)
        string(TOLOWER "${cfg}" lower)
        tlc_test(tlc_harness_update_spec_${lower} HarnessUpdate ${cfg}.cfg pass)
    endforeach()
    foreach(witness Busy:NeverCut Keep:NoBreakerKept Retry:BrokenOnce RetryLatest:BrokenOnce Rate:NotEarly
            NoPin:TurnsOnGood Ceiling:UnderCeiling)
        string(REPLACE ":" ";" parts "${witness}")
        list(GET parts 0 fault)
        list(GET parts 1 property)
        string(TOLOWER "${fault}" lower)
        tlc_test(tlc_harness_update_witness_${lower} HarnessUpdate witnesses/WHarnessUpdate${fault}.cfg invariant
                 PROPERTY ${property})
    endforeach()
    # Seeds 1 to 16: even seeds a harness that checks (a ceiling on every sixth), odd ones a harness that cannot; 5 and
    # 16 pinned by the person; 3, 7, 11 and 15 go back from a version that stops an AI.
    foreach(seed RANGE 1 16)
        tlc_test(tlc_harness_update_trace_seed_${seed} HarnessUpdateTrace HarnessUpdateTrace.cfg pass
                 SIMPLEWALK harness_update_walk DATA HarnessUpdateTraceData SEED ${seed} STEPS 200)
    endforeach()
    foreach(fault busy keep nopin rate)
        tlc_test(tlc_harness_update_trace_faulty_${fault}_rejected HarnessUpdateTrace HarnessUpdateTrace.cfg deadlock
                 SIMPLEWALK harness_update_walk DATA HarnessUpdateTraceData SEED 1 STEPS 200 FAULTY ${fault})
    endforeach()
endif()

# The server's terminals (docs/terminals.md). terminals_unit_*: the book's decisions and refusals, the input modes,
# the rows painted from a real lib/vterm, the terminals in the sessions state and what a window paints, logic only.
# terminals_functional_*: shells on real pseudoterminals, each case in a directory of its own under the build tree.
add_executable(terminals_test terminals_test.cpp)
target_link_libraries(terminals_test PRIVATE nexus_terminal_host)
target_compile_options(terminals_test PRIVATE ${warnings})
foreach(group book modes rows state paint)
    add_test(NAME terminals_unit_${group} COMMAND terminals_test ${group})
    set_tests_properties(terminals_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
if(NOT WIN32)
    add_executable(terminals_functional terminals_functional.cpp)
    target_link_libraries(terminals_functional PRIVATE nexus_terminal_host)
    target_compile_options(terminals_functional PRIVATE ${warnings})
    foreach(group create modes resize exit close env owner)
        add_test(NAME terminals_functional_${group} COMMAND terminals_functional ${group}
                 ${CMAKE_CURRENT_BINARY_DIR}/terminals_work/${group})
        set_tests_properties(terminals_functional_${group} PROPERTIES LABELS functional TIMEOUT 30)
    endforeach()
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/terminals_work)
    # A shell that ends between the host's read and its waitpid, made by the preloaded shim (tests/fs_fault_shim.c):
    # Linux only.
    if(TARGET nexus_fs_fault_shim)
        add_dependencies(terminals_functional nexus_fs_fault_shim)
        add_test(NAME terminals_functional_drain COMMAND terminals_functional drain
                 ${CMAKE_CURRENT_BINARY_DIR}/terminals_work/drain)
        set_tests_properties(terminals_functional_drain PROPERTIES LABELS functional TIMEOUT 30
            ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:nexus_fs_fault_shim>")
    endif()
endif()
