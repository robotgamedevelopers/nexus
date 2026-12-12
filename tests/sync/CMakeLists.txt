# Tests of the states mosh's transport keeps in step (src/sync), with three labels:
#   unit           sync_test: the states' diffs on random pairs, the properties mosh's Transport relies on (through a
#                  test-only copy of its bookkeeping, fake_mosh.h), the server's rules and the window's mirror; logic
#                  only
#   model          TLC: Link.tla, its reversed witnesses, and the code's walks (link_walk) checked against it. Needs
#                  TLA2TOOLS_JAR and java.
#   model_nightly  TLC: Link.tla on its largest instances

set(warnings ${NEXUS_WARNINGS})

# crafted_tables.cpp is the one source of sync_test that includes schema's generated header, so the rest compiles
# beside it.
add_executable(sync_test sync_test.cpp crafted_tables.cpp)
target_link_libraries(sync_test PRIVATE nexus_sync)
# The fixtures: bytes main's code wrote (account-choice-before-email.init) and a forwarding server's config.
target_compile_definitions(sync_test PRIVATE NEXUS_SYNC_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
target_compile_options(sync_test PRIVATE ${warnings})

# The window's link making its session again (src/sync/redial.h): logic only, so it builds everywhere sync_test does.
add_executable(redial_test redial_test.cpp)
target_link_libraries(redial_test PRIVATE nexus_sync)
target_compile_options(redial_test PRIVATE ${warnings})

# Attention (src/sync/attention.h): the marks, the windows' views, the view reports and the notifications, and the
# hub's part. Logic only: the clock is an argument.
add_executable(attention_test attention_test.cpp)
target_link_libraries(attention_test PRIVATE nexus_sync)
target_compile_options(attention_test PRIVATE ${warnings})

# The "Disconnected" card's notice (src/sync/disconnected.h): logic only, so it builds everywhere sync_test does.
add_executable(disconnected_test disconnected_test.cpp)
target_link_libraries(disconnected_test PRIVATE nexus_sync)
target_compile_options(disconnected_test PRIVATE ${warnings})

# The wire version (src/sync/formats.h, t-wire-version): each end's Hello and decision.
add_executable(formats_test formats_test.cpp)
target_link_libraries(formats_test PRIVATE nexus_sync)
target_compile_options(formats_test PRIVATE ${warnings})

# A native service that fails (src/sync/hub.cpp): the session is told the service and its cause. Logic, and the packaged
# server bundle with one service, written in the test's own directory.
add_executable(native_service_test native_service_test.cpp)
target_link_libraries(native_service_test PRIVATE nexus_sync)
target_compile_options(native_service_test PRIVATE ${warnings})
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native-service-test")

# A queue of any length reaching a window over several frames (src/sync/pacer.h): logic only, through fake_mosh.h.
add_executable(queue_frames_test queue_frames_test.cpp)
target_link_libraries(queue_frames_test PRIVATE nexus_sync)
target_compile_options(queue_frames_test PRIVATE ${warnings})

# The credits check at a switch of account (src/sync/credit_checks.h) and the hub's part in it: logic only, the clock
# an argument, the lookups the test's own answers.
add_executable(credit_checks_test credit_checks_test.cpp)
target_link_libraries(credit_checks_test PRIVATE nexus_sync)
target_compile_options(credit_checks_test PRIVATE ${warnings})

# /merge (src/sync/merge.h, src/sync/hub_merge.cpp, docs/merge.md): the interleave and its attribution, the trim from
# the oldest end, the highest model and effort and its refusal, the opening, lowercase names, the state machine, and the
# hub's merge and its failure's restore. Logic only: the clock is an argument, the store in memory, the AI the test's.
add_executable(merge_test merge_test.cpp)
target_link_libraries(merge_test PRIVATE nexus_sync)
target_compile_options(merge_test PRIVATE ${warnings})
# The hub's merge walk (models/MergeTrace.tla), /merge and /close all: the real hub over a store in memory.
add_executable(merge_walk merge_walk.cpp)
target_link_libraries(merge_walk PRIVATE nexus_sync)
target_compile_options(merge_walk PRIVATE ${warnings})

# What an AI is given of a message on the bus (src/sync/bus_envelope.h, audit BUS-1): logic only, the mark's random
# source an argument.
add_executable(bus_envelope_test bus_envelope_test.cpp)
target_link_libraries(bus_envelope_test PRIVATE nexus_sync)
target_compile_options(bus_envelope_test PRIVATE ${warnings})

# The client UI bundle from the server (src/sync/ui_bundle.h, models/UiBundle.tla): the stamp, each end's decision,
# the state's diff and the Hello. Logic only.
add_executable(ui_bundle_test ui_bundle_test.cpp)
target_link_libraries(ui_bundle_test PRIVATE nexus_sync)
target_compile_options(ui_bundle_test PRIVATE ${warnings})
# Its walk (models/UiBundleTrace.tla): the real decisions of both ends, driven by a seeded random walk.
add_executable(ui_bundle_walk ui_bundle_walk.cpp)
target_link_libraries(ui_bundle_walk PRIVATE nexus_sync)
target_compile_options(ui_bundle_walk PRIVATE ${warnings})
# The server's source of it (src/server/ui_bundle_source.h), where the build has the server's parts: its file in the
# test's own directory.
if(NEXUS_SERVER_PARTS)
    add_executable(ui_bundle_source_test ui_bundle_source_test.cpp)
    target_link_libraries(ui_bundle_source_test PRIVATE nexus_ui_bundle_source)
    target_compile_options(ui_bundle_source_test PRIVATE ${warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ui-bundle-source-test")
    add_test(NAME sync_unit_ui_bundle_source COMMAND ui_bundle_source_test
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ui-bundle-source-test")
    set_tests_properties(sync_unit_ui_bundle_source PROPERTIES LABELS unit TIMEOUT 30)
endif()

add_dependencies(model_checks sync_test redial_test attention_test disconnected_test formats_test queue_frames_test
    bus_envelope_test)

# A measurement, not a test: encode and decode times of the sessions diff and the actions in each format
# (wire_bench.cpp says which messages). Run by hand (`cmake --build build --target wire_bench`); it reads the clock, and
# is left out of the default build, so CI never spends its 2 minutes on it.
add_executable(wire_bench EXCLUDE_FROM_ALL wire_bench.cpp)
target_link_libraries(wire_bench PRIVATE nexus_sync)
target_compile_options(wire_bench PRIVATE ${warnings})

# The walks TLC checks, on Linux and macOS only (NEXUS_SERVER_PARTS in CMakeLists.txt).
if(NEXUS_SERVER_PARTS)
    add_executable(link_walk link_walk.cpp)
    target_link_libraries(link_walk PRIVATE nexus_sync)
    target_compile_options(link_walk PRIVATE ${warnings})

    # The secret dialog's walk (src/sync/secrets.h through the hub and Drivers over a fake harness, and the windows'
    # prompts), for SecretsTrace.tla.
    add_executable(secrets_walk secrets_walk.cpp)
    target_link_libraries(secrets_walk PRIVATE nexus_durable nexus_drivers)
    target_include_directories(secrets_walk PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_options(secrets_walk PRIVATE ${warnings})

    # In-app sign-in's walk (src/sync/signin.h through the hub, and the windows' openers and gates), for
    # SignInTrace.tla.
    add_executable(signin_walk signin_walk.cpp)
    target_link_libraries(signin_walk PRIVATE nexus_sync)
    target_include_directories(signin_walk PRIVATE ${CMAKE_SOURCE_DIR}/tests)
    target_compile_options(signin_walk PRIVATE ${warnings})

    # Sign-in by a pasted code's walk (src/sync/signin.h SignInDesk), for SignInPasteTrace.tla.
    add_executable(signin_paste_walk signin_paste_walk.cpp)
    target_link_libraries(signin_paste_walk PRIVATE nexus_sync)
    target_compile_options(signin_paste_walk PRIVATE ${warnings})

    add_executable(reconnect_walk reconnect_walk.cpp)
    target_link_libraries(reconnect_walk PRIVATE nexus_sync)
    target_compile_options(reconnect_walk PRIVATE ${warnings})

    # The "Disconnected" card's walk (src/sync/disconnected.h), for DisconnectedTrace.tla.
    add_executable(disconnected_walk disconnected_walk.cpp)
    target_link_libraries(disconnected_walk PRIVATE nexus_sync)
    target_compile_options(disconnected_walk PRIVATE ${warnings})

    # The pacer's walk (src/sync/pacer.h through Sessions' diffs and fake_mosh.h), for QueueFramesTrace.tla.
    add_executable(queue_frames_walk queue_frames_walk.cpp)
    target_link_libraries(queue_frames_walk PRIVATE nexus_sync)
    target_compile_options(queue_frames_walk PRIVATE ${warnings})

    # The window's problem lines' walk (src/sync/problem_lines.h), for ProblemLinesTrace.tla.
    add_executable(problem_lines_walk problem_lines_walk.cpp)
    target_link_libraries(problem_lines_walk PRIVATE nexus_sync)
    target_compile_options(problem_lines_walk PRIVATE ${warnings})

    # The window's sign-in notices' walk (src/sync/sign_in_notices.h), for SignInNoticeTrace.tla.
    add_executable(sign_in_notice_walk sign_in_notice_walk.cpp)
    target_link_libraries(sign_in_notice_walk PRIVATE nexus_sync)
    target_compile_options(sign_in_notice_walk PRIVATE ${warnings})

    # The wire version's walk (src/sync/formats.h, the decision on two Hellos), for HelloTrace.tla.
    add_executable(hello_walk hello_walk.cpp)
    target_link_libraries(hello_walk PRIVATE nexus_sync)
    target_compile_options(hello_walk PRIVATE ${warnings})

    # The secret desk's memory of ended requests (src/sync/secrets.h SecretDesk at a model's size), for
    # SecretsEndedTrace.tla.
    add_executable(secrets_ended_walk secrets_ended_walk.cpp)
    target_link_libraries(secrets_ended_walk PRIVATE nexus_sync)
    target_compile_options(secrets_ended_walk PRIVATE ${warnings})

    add_dependencies(model_checks link_walk secrets_walk signin_walk signin_paste_walk reconnect_walk disconnected_walk
        problem_lines_walk hello_walk queue_frames_walk secrets_ended_walk)
endif()

# sync_test's cases in shards, by their index in kCases (`sync_test --shard=K/N`), so that each runs side by side with
# the others on every pull request (tier_pr), and the heavy ones (a second or more in a Debug build: the read path's
# fuzz) in one test of their own, in the nightly (tests/tiers.txt). Every case runs in exactly one of them; a shard
# with no case fails. The whole was one test in the nightly (12.7 s macOS Debug), so a case broken by a merge was found
# only by the deploy's `ctest -L unit` (format4_read_caps after #859, 2026-12-03).
# A case's shard is by its name (sync_test.cpp shardOf), so adding a case moves no other. The slow cases (half a second
# or more in a macOS Debug build, several seconds through Android's qemu) are in no shard: each is a test of its own,
# so no shard carries one past its limit (2026-12-05: shards 1 and 3 hit 30 s on the Android job, three times, as a
# slow case moved between shards when a case was added before it). sync_unit_slow_list holds this list equal to the
# cases sync_test.cpp marks slow.
set(sync_unit_shards 12)
math(EXPR sync_unit_last "${sync_unit_shards} - 1")
foreach(shard RANGE ${sync_unit_last})
    add_test(NAME sync_unit_shard_${shard} COMMAND sync_test --shard=${shard}/${sync_unit_shards})
    set_tests_properties(sync_unit_shard_${shard} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
set(sync_unit_slow_cases format4_read_caps every_command_answered_out_of_credits_and_signed_out
    sessions_diff_apply_random_pairs actions_through_mosh_bookkeeping)
foreach(case ${sync_unit_slow_cases})
    add_test(NAME sync_unit_slow_${case} COMMAND sync_test ${case})
    set_tests_properties(sync_unit_slow_${case} PROPERTIES LABELS unit TIMEOUT 60)
endforeach()
add_test(NAME sync_unit_slow_list COMMAND sync_test --check-slow ${sync_unit_slow_cases})
set_tests_properties(sync_unit_slow_list PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_heavy COMMAND sync_test --heavy)
set_tests_properties(sync_unit_heavy PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_redial COMMAND redial_test)
set_tests_properties(sync_unit_redial PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_attention COMMAND attention_test)
set_tests_properties(sync_unit_attention PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_credit_checks COMMAND credit_checks_test)
set_tests_properties(sync_unit_credit_checks PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_merge COMMAND merge_test)
set_tests_properties(sync_unit_merge PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_disconnected COMMAND disconnected_test)
set_tests_properties(sync_unit_disconnected PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_formats COMMAND formats_test)
set_tests_properties(sync_unit_formats PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_ui_bundle COMMAND ui_bundle_test)
set_tests_properties(sync_unit_ui_bundle PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME sync_unit_native_service COMMAND native_service_test
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/native-service-test")
set_tests_properties(sync_unit_native_service PROPERTIES LABELS unit TIMEOUT 30)
foreach(group subject_line prompt text_stays_inside random_marks summary_lines)
    add_test(NAME sync_unit_bus_envelope_${group} COMMAND bus_envelope_test ${group})
    set_tests_properties(sync_unit_bus_envelope_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()
# One test per case, so that each is well under a second and they run side by side.
foreach(case ten_mib_to_a_fresh_window ten_mib_to_a_reconnecting_window older_window_gets_a_prefix_and_a_problem
        queue_runs_on_the_wire)
    add_test(NAME sync_unit_queue_frames_${case} COMMAND queue_frames_test ${case})
    set_tests_properties(sync_unit_queue_frames_${case} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

# Reconnect.tla (models/Reconnect.tla): the spec with every property on three servers in turn, its reversed witnesses
# (the link that never makes a session again, the one that does only when its server says it ended, a backoff that
# never ends, and a session made from a kept CONNECT line), and the code's walks (reconnect_walk) checked against it,
# with two faulty walks rejected (no step of the spec reaches their next state: a deadlock).
tlc_test(tlc_reconnect_spec Reconnect MCReconnect.cfg pass)
tlc_test(tlc_reconnect_witness_once       WReconnectOnce      WReconnectOnce.cfg      liveness)
tlc_test(tlc_reconnect_witness_only_ended WReconnectOnlyEnded WReconnectOnlyEnded.cfg liveness)
tlc_test(tlc_reconnect_witness_gives_up   WReconnectGivesUp   WReconnectGivesUp.cfg   liveness)
tlc_test(tlc_reconnect_witness_cached     WReconnectCached    WReconnectCached.cfg    action PROPERTY DialsLive)
foreach(seed 1 2 3 4)
    tlc_test(tlc_reconnect_trace_seed_${seed} ReconnectTrace ReconnectTrace.cfg pass RECONNECTWALK SEED ${seed} STEPS 1000)
endforeach()
tlc_test(tlc_reconnect_trace_faulty_cached_rejected ReconnectTrace ReconnectTrace.cfg deadlock
         RECONNECTWALK SEED 1 STEPS 1000 FAULTY cached)
tlc_test(tlc_reconnect_trace_faulty_no_reset_rejected ReconnectTrace ReconnectTrace.cfg deadlock
         RECONNECTWALK SEED 1 STEPS 1000 FAULTY no-reset)

# ProblemLines.tla (models/ProblemLines.tla): the window's problem line per tab (session isolation), with every
# property, its reversed witness (main's one line for the window, drawn on whichever tab shows), and the code's walks
# (problem_lines_walk) checked against it, with the faulty walk of main's line rejected (a deadlock).
tlc_test(tlc_problem_lines_spec ProblemLines MCProblemLines.cfg pass)
tlc_test(tlc_problem_lines_witness_global WProblemLinesGlobal witnesses/WProblemLinesGlobal.cfg invariant
         PROPERTY DrawnIsOwn)
foreach(seed 1 2 3 4)
    tlc_test(tlc_problem_lines_trace_seed_${seed} ProblemLinesTrace ProblemLinesTrace.cfg pass
             SIMPLEWALK problem_lines_walk DATA ProblemLinesTraceData SEED ${seed} STEPS 1000)
endforeach()
tlc_test(tlc_problem_lines_trace_faulty_global_rejected ProblemLinesTrace ProblemLinesTrace.cfg deadlock
         SIMPLEWALK problem_lines_walk DATA ProblemLinesTraceData SEED 1 STEPS 1000 FAULTY global)

# SignInNotice.tla (models/SignInNotice.tla): the window's sign-in notice per session, each with an end (Glenn,
# 2026-12-01: "the notice about sign-in is stuck on my screen"), with every property, its reversed witnesses (main's
# notice that no key ended and no frame swept), and the code's walks (sign_in_notice_walk) checked against it, with the
# faulty walk of main rejected (a deadlock).
tlc_test(tlc_sign_in_notice_spec SignInNotice MCSignInNotice.cfg pass)
tlc_test(tlc_sign_in_notice_witness_stuck WSignInNoticeStuck witnesses/WSignInNoticeStuck.cfg invariant
         PROPERTY EndsOnAct)
tlc_test(tlc_sign_in_notice_witness_orphan WSignInNoticeStuck witnesses/WSignInNoticeOrphan.cfg invariant
         PROPERTY ProgressWhileRunning)
foreach(seed 1 2 3 4)
    tlc_test(tlc_sign_in_notice_trace_seed_${seed} SignInNoticeTrace SignInNoticeTrace.cfg pass
             SIMPLEWALK sign_in_notice_walk DATA SignInNoticeTraceData SEED ${seed} STEPS 1000)
endforeach()
tlc_test(tlc_sign_in_notice_trace_faulty_stuck_rejected SignInNoticeTrace SignInNoticeTrace.cfg deadlock
         SIMPLEWALK sign_in_notice_walk DATA SignInNoticeTraceData SEED 1 STEPS 1000 FAULTY stuck)

# Disconnected.tla (models/Disconnected.tla): the window's "Disconnected" card, with every property on every tab kind,
# its reversed witnesses (a card with no grace, one that blinks while the loss lasts, one that a reconnect never clears,
# one over terminal tabs too), and the code's walks (disconnected_walk) checked against it, with two faulty walks
# rejected (no step of the spec reaches their next state: a deadlock).
tlc_test(tlc_disconnected_spec Disconnected MCDisconnected.cfg pass)
tlc_test(tlc_disconnected_witness_no_grace WDisconnectedNoGrace witnesses/WDisconnectedNoGrace.cfg action PROPERTY NoFlash)
tlc_test(tlc_disconnected_witness_blink    WDisconnectedBlink   witnesses/WDisconnectedBlink.cfg   action PROPERTY NoBlink)
tlc_test(tlc_disconnected_witness_sticky   WDisconnectedSticky  witnesses/WDisconnectedSticky.cfg  liveness)
tlc_test(tlc_disconnected_witness_terminal WDisconnectedTerminal witnesses/WDisconnectedTerminal.cfg invariant
         PROPERTY TerminalsFree)
foreach(seed 1 2 3 4)
    tlc_test(tlc_disconnected_trace_seed_${seed} DisconnectedTrace DisconnectedTrace.cfg pass
             SIMPLEWALK disconnected_walk DATA DisconnectedTraceData SEED ${seed} STEPS 1000)
endforeach()
tlc_test(tlc_disconnected_trace_faulty_no_grace_rejected DisconnectedTrace DisconnectedTrace.cfg deadlock
         SIMPLEWALK disconnected_walk DATA DisconnectedTraceData SEED 1 STEPS 1000 FAULTY no-grace)
tlc_test(tlc_disconnected_trace_faulty_terminal_rejected DisconnectedTrace DisconnectedTrace.cfg deadlock
         SIMPLEWALK disconnected_walk DATA DisconnectedTraceData SEED 1 STEPS 1000 FAULTY terminal)

# Hello.tla (models/Hello.tla): the wire version, each end's decision on the other's Hello, on six releases with every
# property, its reversed witnesses (a window whose floor is the server's, kinds added within one format, a refusal
# naming the wrong end, a link above the older end's format, a link below the window's floor, a server's floor raised
# past the release before it), and the code's walks
# (hello_walk) checked against it, with two faulty walks rejected.
tlc_test(tlc_hello_spec MCHello MCHello.cfg pass)
tlc_test(tlc_hello_witness_no_floor   WHelloNoFloor   witnesses/WHelloNoFloor.cfg   invariant PROPERTY NoSilentDrop)
tlc_test(tlc_hello_witness_no_raise   WHelloNoRaise   witnesses/WHelloNoRaise.cfg   invariant PROPERTY NoSilentDrop)
tlc_test(tlc_hello_witness_wrong_side WHelloWrongSide witnesses/WHelloWrongSide.cfg invariant PROPERTY NamesOlder)
tlc_test(tlc_hello_witness_link_above WHelloLinkAbove witnesses/WHelloLinkAbove.cfg invariant PROPERTY LinkWithinBounds)
tlc_test(tlc_hello_witness_below_floor WHelloBelowFloor witnesses/WHelloBelowFloor.cfg invariant
         PROPERTY LinkWithinBounds)
tlc_test(tlc_hello_witness_swap_refused WHelloSwapRefused witnesses/WHelloSwapRefused.cfg invariant PROPERTY SwapLinks)
foreach(seed 1 2 3 4)
    tlc_test(tlc_hello_trace_seed_${seed} HelloTrace HelloTrace.cfg pass
             SIMPLEWALK hello_walk DATA HelloTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_hello_trace_faulty_floor_rejected HelloTrace HelloTrace.cfg deadlock
         SIMPLEWALK hello_walk DATA HelloTraceData SEED 1 STEPS 400 FAULTY floor)
tlc_test(tlc_hello_trace_faulty_side_rejected HelloTrace HelloTrace.cfg deadlock
         SIMPLEWALK hello_walk DATA HelloTraceData SEED 1 STEPS 400 FAULTY side)

# UiBundle.tla (models/UiBundle.tla): the client UI bundle from the server, on two windows and three bundles with every
# server and window build mix (137,696 states, 7 s on two workers on the studio), its reversed witnesses (a link that
# carries only while the stamps differ, a window that writes what it has not checked, one that writes over the person's
# own edit), and the code's walks (ui_bundle_walk) checked against it, with a faulty walk rejected.
tlc_test(tlc_ui_bundle_spec MCUiBundle MCUiBundle.cfg pass)
tlc_test(tlc_ui_bundle_witness_unsticky WUiBundleUnsticky witnesses/WUiBundleUnsticky.cfg invariant PROPERTY InSync)
tlc_test(tlc_ui_bundle_witness_no_check WUiBundleNoCheck witnesses/WUiBundleNoCheck.cfg action
         PROPERTY NeverAdoptInvalid)
tlc_test(tlc_ui_bundle_witness_no_base WUiBundleNoBase witnesses/WUiBundleNoBase.cfg action
         PROPERTY WritesOnlyOverBase)
foreach(seed 1 2 3 4)
    tlc_test(tlc_ui_bundle_trace_seed_${seed} UiBundleTrace UiBundleTrace.cfg pass
             SIMPLEWALK ui_bundle_walk DATA UiBundleTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_ui_bundle_trace_faulty_unsticky_rejected UiBundleTrace UiBundleTrace.cfg deadlock
         SIMPLEWALK ui_bundle_walk DATA UiBundleTraceData SEED 1 STEPS 400 FAULTY unsticky)

# TLC (tlc_test is tests/model's): Link.tla on six instances, all properties (states and times on four workers in a
# login session on the studio). MCLink.cfg is two windows sharing one AI's session, one send, queue or stop each,
# with an open entry and a restart (37,306 states, 15 s); MCLinkOne.cfg one window over two AIs' sessions with
# longer ranges (15,680 states, 6 s); MCLinkGrow.cfg one window, one session, two actions, an open entry grown twice
# and a restart (19,050 states, 4 s); MCLinkTabs.cfg one window over two sessions, open entries in both (58,128
# states, 18 s); MCLinkSessions.cfg one window, AI a's session at the start and none for b, creates and ensures
# among two actions of any kind (6,331 states, 2 s); MCLinkEnsure.cfg two windows ensuring the one AI's session
# from none and sending in what they show (70,191 states, 28 s).
# Nightly: MCLinkStops.cfg, two windows sharing a session, two actions each (736,080 states, 2 min 27 s on eight
# workers); MCLinkWide.cfg, two windows over two sessions, one action each, an open entry grown once and a restart
# (171,304 states, 1 min 15 s); MCLinkSessionsWide.cfg, MCLinkSessions.cfg with three actions (240,308 states, 1 min).
# Per commit on eight workers each, timed two at a time on a loaded tlc runner host (16 cores): two windows 21 s, one
# window 12 s, tabs 20 s, ensure 32 s. Alone on an idle 16-thread host (amd-2, 2026-11-15), eight workers against four:
# ensure 16.2 s / 124 CPU s against 28.9 / 116, two windows 11.7 / 88 against 19.4 / 77, so they keep eight. Each has
# a CI shard of its own (SHARD: capped at the shard's budget, 80 s).
tlc_test(tlc_link_two_windows MCLink MCLink.cfg      pass WORKERS 8 SHARD)
tlc_test(tlc_link_one_window  MCLink MCLinkOne.cfg   pass WORKERS 8 SHARD)
tlc_test(tlc_link_grow        MCLink MCLinkGrow.cfg  pass WORKERS 4 NIGHTLY)
tlc_test(tlc_link_tabs        MCLink MCLinkTabs.cfg  pass WORKERS 8 SHARD)
tlc_test(tlc_link_stops       MCLink MCLinkStops.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_link_wide        MCLink MCLinkWide.cfg  pass WORKERS 8 NIGHTLY)
tlc_test(tlc_link_sessions    MCLink MCLinkSessions.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_link_ensure      MCLink MCLinkEnsure.cfg pass WORKERS 8 SHARD)
tlc_test(tlc_link_sessions_wide MCLink MCLinkSessionsWide.cfg pass WORKERS 8 NIGHTLY)

# Reversed witnesses: each broken variant must be rejected by the property named.
tlc_test(tlc_link_witness_apply_again    WLinkApplyAgain     WLinkApplyAgain.cfg     invariant PROPERTY ExactlyOnce)
tlc_test(tlc_link_witness_accept_gap     WLinkAcceptGap      WLinkAcceptGap.cfg      invariant PROPERTY ExactlyOnce)
tlc_test(tlc_link_witness_mirror_again   WLinkMirrorAgain    WLinkMirrorAgain.cfg    invariant PROPERTY ViewMatches)
tlc_test(tlc_link_witness_no_notice      WLinkNoNotice       WLinkNoNotice.cfg       invariant PROPERTY ViewMatches)
tlc_test(tlc_link_witness_queue_again    WLinkQueueAgain     WLinkQueueAgain.cfg     invariant PROPERTY QueueMatches)
tlc_test(tlc_link_witness_tail_misaligned WLinkTailMisaligned WLinkTailMisaligned.cfg invariant PROPERTY ViewMatches)
tlc_test(tlc_link_witness_deliver_short  WLinkDeliverShort   WLinkDeliverShort.cfg   liveness  PROPERTY Converges)
tlc_test(tlc_link_witness_mirror_open    WLinkMirrorOpen     WLinkMirrorOpen.cfg     invariant PROPERTY ViewMatches)
tlc_test(tlc_link_witness_close_keeps_open WLinkCloseKeepsOpen WLinkCloseKeepsOpen.cfg invariant
         PROPERTY EachClosedOnce)
tlc_test(tlc_link_witness_take_newest    WLinkTakeNewest     WLinkTakeNewest.cfg     action    PROPERTY OnlyGrow)
tlc_test(tlc_link_witness_restart_no_cut WLinkRestartNoCut   WLinkRestartNoCut.cfg   invariant PROPERTY LiveSound)
tlc_test(tlc_link_witness_stop_twice     WLinkStopTwice      WLinkStopTwice.cfg      invariant PROPERTY ServerHoldsEach)
tlc_test(tlc_link_witness_id_reuse       WLinkIdReuse        WLinkIdReuse.cfg        invariant PROPERTY IdsNeverReused)
tlc_test(tlc_link_witness_ensure_again   WLinkEnsureAgain    WLinkEnsureAgain.cfg    invariant PROPERTY EnsureMakesOne)
tlc_test(tlc_link_witness_show_newest    WLinkShowNewest     WLinkShowNewest.cfg     invariant PROPERTY ShowsFirst)

# Trace binding: the link code's random walks (link_walk), each a behaviour of Link.tla that ends settled. A walk of
# 400 steps records about 130 and takes TLC about a second; 1000 steps over three windows record 345 and take 8.
foreach(seed 1 2 3 4)
    tlc_test(tlc_link_trace_seed_${seed} LinkTrace LinkTrace.cfg pass LINKWALK SEED ${seed} STEPS 400 WINDOWS 2)
endforeach()
tlc_test(tlc_link_trace_one_window    LinkTrace LinkTrace.cfg pass LINKWALK SEED 5 STEPS 400 WINDOWS 1)
tlc_test(tlc_link_trace_three_windows LinkTrace LinkTrace.cfg pass LINKWALK SEED 6 STEPS 600 WINDOWS 3)

# The binding can fail: a faulty Applier, mirror, tail, close or ensure must be rejected.
foreach(fault applier mirror tail close ensure)
    tlc_test(tlc_link_trace_faulty_${fault}_rejected LinkTrace LinkTrace.cfg invariant PROPERTY TraceMatches
             LINKWALK SEED 1 STEPS 400 WINDOWS 2 FAULTY ${fault})
endforeach()

# Trace binding of the secret dialog (models/SecretsTrace.tla): the code's random walks (secrets_walk), each a
# behaviour of Secrets.tla with every safety property, and each checking that no value's bytes reach a session line,
# the store, a log line, an answer, or a state sent to any window. Each value rides as table bytes, through the wiping
# allocator and the wiped read region (src/sync/tables_actions.cpp), so that path is bound to the model too. The faulty
# walks (a late answer stored anyway, a value in the log) must be rejected.
foreach(seed 1 2 3 4)
    tlc_test(tlc_secrets_trace_seed_${seed} SecretsTrace SecretsTrace.cfg pass SECWALK SEED ${seed} STEPS 2000)
endforeach()
# Seed 7: a walk with late answers in it (two, both played; seed 9 had them until the older window left the walk,
# 2026-12-01); seeds 1 to 6 have none.
tlc_test(tlc_secrets_trace_faulty_store-late_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY TraceMatches
         SECWALK SEED 7 STEPS 2000 FAULTY store-late)
# The echo is injected into the code (SecretDesk::injectEchoFault): the value reaches server.log's bytes, and the
# code-side invariant names it.
tlc_test(tlc_secrets_trace_faulty_echo_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY CodeNoSecretInLog
         SECWALK SEED 1 STEPS 2000 FAULTY echo)
# A session asker's `secret` line dropped before Drivers::tellSecret never reaches the driver's standard input, and one
# carrying the value on the driver's standard input is caught by CodeNoSecretToAsker.
tlc_test(tlc_secrets_trace_faulty_driver_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY TraceMatches
         SECWALK SEED 1 STEPS 2000 FAULTY driver)
tlc_test(tlc_secrets_trace_faulty_driver-echo_rejected SecretsTrace SecretsTrace.cfg invariant
         PROPERTY CodeNoSecretToAsker SECWALK SEED 1 STEPS 2000 FAULTY driver-echo)
# A retired login's refusals left out of the askers' sessions: the step's session lines are not the spec's.
tlc_test(tlc_secrets_trace_faulty_retire-silent_rejected SecretsTrace SecretsTrace.cfg invariant PROPERTY TraceMatches
         SECWALK SEED 1 STEPS 2000 FAULTY retire-silent)

# The desk's memory of ended requests (models/SecretsEnded.tla): a late answer is taken exactly when Secrets.tla takes
# it, however many requests ended since. The spec on two accounts, five requests and room for two; its reversed
# witnesses (forget the oldest whatever it is; keep every expired one); the code's walks; a walk with the oldest
# forgotten whatever it is must be rejected.
tlc_test(tlc_secrets_ended_spec SecretsEnded SecretsEnded.cfg pass)
tlc_test(tlc_secrets_ended_witness_oldest WSecEndedOldest WSecEndedOldest.cfg invariant PROPERTY KeptAgrees)
tlc_test(tlc_secrets_ended_witness_keep_expired WSecEndedKeepExpired WSecEndedKeepExpired.cfg invariant
         PROPERTY KeptAgrees)
foreach(seed 1 2 3 4)
    tlc_test(tlc_secrets_ended_trace_seed_${seed} SecretsEndedTrace SecretsEndedTrace.cfg pass
             SIMPLEWALK secrets_ended_walk DATA SecretsEndedTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_secrets_ended_trace_faulty_oldest_rejected SecretsEndedTrace SecretsEndedTrace.cfg deadlock
         SIMPLEWALK secrets_ended_walk DATA SecretsEndedTraceData SEED 1 STEPS 400 FAULTY oldest)

# Trace binding of in-app sign-in (models/SignInTrace.tla): the code's random walks (signin_walk), each a behaviour of
# SignIn.tla with every safety property, the windows' views never holding a login and no log line any value. The
# faulty walks (a takeover that starts a second process, a callback replayed twice, a gate that takes a stray request)
# must each be rejected by the rule they break, on the code's own record. The claim fault runs on seed 2: seed 1's walk
# takes no takeover since the walk gained the late print and the fallback, so its fault is never played. Seed 22's walk
# prints a login late while the paste the fallback asked for is open (it counts print-while-asked), which must close it.
foreach(seed 1 2 3 4 22)
    tlc_test(tlc_signin_trace_seed_${seed} SignInTrace SignInTrace.cfg pass SIGNWALK SEED ${seed} STEPS 6000 CAP 80)
endforeach()
tlc_test(tlc_signin_trace_faulty_claim_rejected SignInTrace SignInTrace.cfg invariant
         PROPERTY CodeOneProcessPerAccount SIGNWALK SEED 2 STEPS 6000 FAULTY claim CAP 80)
tlc_test(tlc_signin_trace_faulty_callback_rejected SignInTrace SignInTrace.cfg invariant
         PROPERTY CodeOneCallbackPerFlow SIGNWALK SEED 1 STEPS 6000 FAULTY callback CAP 80)
tlc_test(tlc_signin_trace_faulty_stray_rejected SignInTrace SignInTrace.cfg invariant
         PROPERTY CodeGateForwardsOnlyMatching SIGNWALK SEED 1 STEPS 6000 FAULTY stray CAP 80)
# A person's choice of an account that asks for its sign-in whatever its vendor said (the card on stella's codex-main,
# 2026-12-04): the walk's `need` after its `select`, for an account nothing refused, is no step of SignIn's Need.
tlc_test(tlc_signin_trace_faulty_select_rejected SignInTrace SignInTrace.cfg deadlock
         SIGNWALK SEED 1 STEPS 6000 FAULTY select CAP 80)
# The same hostile gate checked without the gate's own rules (SignInTraceHostile.cfg): the server's check of the
# callback's state (SignInDesk::callback) holds CallbackOnlyMatching on its own, and with that check gone too (the walk's
# stray-replay) the trace is rejected by it.
tlc_test(tlc_signin_trace_hostile_seed_1 SignInTrace SignInTraceHostile.cfg pass SIGNWALK SEED 1 STEPS 6000
         FAULTY stray CAP 80)
tlc_test(tlc_signin_trace_faulty_stray_replay_rejected SignInTrace SignInTraceHostile.cfg invariant
         PROPERTY CodeCallbackOnlyMatching SIGNWALK SEED 1 STEPS 6000 FAULTY stray-replay CAP 80)

# Trace binding of sign-in by a pasted code (models/SignInPasteTrace.tla): the desk's random walks (signin_paste_walk),
# each a behaviour of SignInPaste.tla with every safety property, no log line or notice holding a code or the URL. The
# faulty walk (a code taken from a window that does not hold the flow) must be rejected by CodeCodeOnlyFromHolder.
foreach(seed 1 2 4)
    tlc_test(tlc_signin_paste_trace_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass PASTEWALK SEED ${seed}
             STEPS 600)
endforeach()
tlc_test(tlc_signin_paste_trace_faulty_code_rejected SignInPasteTrace SignInPasteTrace.cfg invariant
         PROPERTY CodeCodeOnlyFromHolder PASTEWALK SEED 1 STEPS 600 FAULTY code)
# The same binding for a Claude account (SignInPaste.tla with Listens: `claude auth login`'s paste page, or the
# redirect its listener takes): the walk's window on the server's machine also sends its browser's redirect up. Its
# faulty walk (a code taken after the redirect was replayed, a redirect replayed after the code) must be rejected by
# CodeOneAnswerPerFlow.
foreach(seed 1 2)
    tlc_test(tlc_signin_paste_trace_claude_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass PASTEWALK
             SEED ${seed} STEPS 600 FAULTY claude)
endforeach()
tlc_test(tlc_signin_paste_trace_claude_faulty_answer_rejected SignInPasteTrace SignInPasteTrace.cfg invariant
         PROPERTY CodeOneAnswerPerFlow PASTEWALK SEED 1 STEPS 600 FAULTY claude-answer)
# The same binding for a Grok account (SignInPaste.tla with Device: the vendor's device page, opened by whichever
# window holds the flow, approved there). Its faulty walk (a code taken from the holder of a device flow, which asked
# for none) must be rejected by CodeNoCodeToDevice.
foreach(seed 1 2)
    tlc_test(tlc_signin_paste_trace_device_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass PASTEWALK
             SEED ${seed} STEPS 600 FAULTY device)
endforeach()
tlc_test(tlc_signin_paste_trace_device_faulty_rejected SignInPasteTrace SignInPasteTrace.cfg invariant
         PROPERTY CodeNoCodeToDevice PASTEWALK SEED 1 STEPS 600 FAULTY device-code)
# The same binding for a Codex account (SignInPaste.tla with DeviceOff: each claim says whether its window is off the
# server's machine; the device flow exactly then, the browser flow otherwise). Its faulty walk (the flag ignored, the
# browser flow always) must be rejected by CodeDeviceOnlyOffMachine.
foreach(seed 1 2)
    tlc_test(tlc_signin_paste_trace_codex_seed_${seed} SignInPasteTrace SignInPasteTrace.cfg pass PASTEWALK
             SEED ${seed} STEPS 600 FAULTY codex)
endforeach()
tlc_test(tlc_signin_paste_trace_codex_faulty_rejected SignInPasteTrace SignInPasteTrace.cfg invariant
         PROPERTY CodeDeviceOnlyOffMachine PASTEWALK SEED 1 STEPS 600 FAULTY codex-off)

# GreyCursor.tla (models/GreyCursor.tla): grey means stopped. One session's state cursor, the server's activity to the
# window's look, every property, and its reversed witnesses: work held behind a model limit shown idle after a restart
# (IdleMeansStopped), and a lost link drawn as the idle square (GreyMeansStopped).
tlc_test(tlc_grey_cursor_spec GreyCursor GreyCursor.cfg pass)
tlc_test(tlc_grey_cursor_witness_limit_idle WGreyLimitIdle witnesses/WGreyLimitIdle.cfg invariant PROPERTY BrokenIdle)
tlc_test(tlc_grey_cursor_witness_lost_solid WGreyLostSolid witnesses/WGreyLostSolid.cfg invariant PROPERTY BrokenGrey)

# StopGrey.tla (models/StopGrey.tla): stop means grey (Glenn, 2026-12-09). The person's stop paths (Command-Escape,
# /stop, /stop all, /clear and Command-W on an AI's last tab, /close all's fresh session) end the turn and leave the
# cursor grey unless work is genuinely live; every property, and its reversed witnesses: a declaration of a cleared
# conversation holding it blue (StopMeansGrey), /stop all stopping the shown session only (StopAllEndsEvery), and a
# finished job's declaration never released (FinishedReleased).
tlc_test(tlc_stop_grey_spec StopGrey StopGrey.cfg pass)
# The same safety with the harness's own timers, which the stop ends with the harness's process (Glenn, 2026-12-10), on
# one session: with two it nears the 60 s cap.
tlc_test(tlc_stop_grey_harness StopGrey StopGreyHarness.cfg pass)
# Its liveness apart (FinishedReleased, BlankSlateGoesGrey): with the safety in one cfg it outruns the 60 s cap.
tlc_test(tlc_stop_grey_live StopGrey StopGreyLive.cfg pass)
# The person's restart (StopGrey.tla RestartBy): the stop's own blank slate, then the person's leaves the AI ready, and
# restart-ai leaves a stop the person made.
tlc_test(tlc_stop_grey_restart StopGrey StopGreyRestart.cfg pass NIGHTLY CAP 900)
tlc_test(tlc_stop_grey_restart_live StopGrey StopGreyRestartLive.cfg pass NIGHTLY CAP 900)
# The same with another AI's message (MaxMail 1): a restart drops it only with its sender told (MailKept, DroppedTold).
tlc_test(tlc_stop_grey_restart_mail StopGrey StopGreyRestartMail.cfg pass NIGHTLY CAP 1800)
# The blank slate drops another AI's message only with its sender told (DroppedTold; Hub::dropMail): one that tells
# nobody must be rejected.
tlc_test(tlc_stop_grey_witness_drops_silently StopGrey witnesses/WStopGreyDropsSilently.cfg invariant PROPERTY DroppedTold)
tlc_test(tlc_stop_grey_witness_restart_keeps_queue StopGrey witnesses/WStopGreyRestartKeepsQueue.cfg action
         PROPERTY RestartLeavesBlankSlate)
tlc_test(tlc_stop_grey_witness_admin_restart_releases StopGrey witnesses/WStopGreyAdminRestartReleases.cfg action
         PROPERTY RestartAiKeepsTheStop)
tlc_test(tlc_stop_grey_witness_old_holds WStopGreyOldHolds witnesses/WStopGreyOldHolds.cfg invariant PROPERTY StopMeansGrey)
tlc_test(tlc_stop_grey_witness_stop_all_shown WStopGreyStopAllShown witnesses/WStopGreyStopAllShown.cfg invariant
         PROPERTY StopAllEndsEvery)
# A finished job's declaration is released, the AI's wait or not (FinishedReleased): rejected with no sweep, and with a
# job whose wrapper died before it wrote an exit code read as running.
tlc_test(tlc_stop_grey_witness_no_sweep WStopGreyNoSweep witnesses/WStopGreyNoSweep.cfg liveness)
tlc_test(tlc_stop_grey_witness_killed_running WStopGreyKilledRunning witnesses/WStopGreyKilledRunning.cfg liveness)
# The blank slate (Glenn, 2026-12-09: /stop all and every session tab closed): one server action that ends every turn,
# drops the queue, the person's given-back words, the self-wakes and the declarations, and stops the sub-agents
# (BlankSlateEmpty), rejected when it keeps any one of them. Every stop of the person's is the blank slate (Glenn,
# 2026-12-10: "stop clears queued prompts" / "its a blank slate. tabula rasa."): the plain stop as it was before, the
# session on screen only and its queue kept, is rejected (NoTurnWhileStopped: the queue opened a turn while stopped).
foreach(row "queue;Queue" "wake;Wake" "own;Own" "agents;Agents" "steer;Steer")
    list(GET row 0 slug)
    list(GET row 1 part)
    tlc_test(tlc_stop_grey_witness_blank_keeps_${slug} WStopGreyBlankKeeps${part}
             witnesses/WStopGreyBlankKeeps${part}.cfg invariant PROPERTY BlankSlateEmpty)
endforeach()
tlc_test(tlc_stop_grey_witness_stop_keeps_queue WStopGreyStopKeepsQueue witnesses/WStopGreyStopKeepsQueue.cfg action
         PROPERTY NoTurnWhileStopped)
# Another AI's message waiting for the AI's next turn is never lost by the blank slate (MailKept): closing every tab
# drops it, accounted for, its sender told (DroppedTold); rejected when it is lost unaccounted for.
tlc_test(tlc_stop_grey_mail_spec StopGrey StopGreyMail.cfg pass)
tlc_test(tlc_stop_grey_witness_blank_loses_mail WStopGreyBlankLosesMail witnesses/WStopGreyBlankLosesMail.cfg invariant
         PROPERTY MailKept)
# Stay stopped (Glenn, 2026-12-09: "When I go /stop I want everything to end. No timers. Don't wake up unless I talk to
# you."): while the AI is stopped no turn opens but by the person (NoTurnWhileStopped), rejected when its own self-wake
# or another AI's message opens one; grey iff nothing runs while stopped or out of credits (StoppedGreyIffNotLive),
# rejected when a held declaration or wake, or what is pending while out of credits, shows the AI at work, or when a
# timer the AI set in its harness's own process outlives the stop and fires (Glenn, 2026-12-10); who reads a stopped AI
# as stopped (WhoSaysStopped), rejected when it reads it as idle or working (2026-12-10, t-v1-stopped-state); and mail
# held while stopped is given once the person prompts (HeldMailGiven, on one session).
tlc_test(tlc_stop_grey_mail_live StopGrey StopGreyMailLive.cfg pass)
foreach(row "self_wake_fires;SelfWakeFires;action;NoTurnWhileStopped" "peer_opens;PeerOpens;action;NoTurnWhileStopped"
        "decl_holds_blue;DeclHoldsBlue;invariant;StoppedGreyIffNotLive"
        "out_shows_working;OutShowsWorking;invariant;StoppedGreyIffNotLive"
        "peer_given_back;PeerGivenBack;action;NoTurnWhileStopped"
        "harness_timer_fires;HarnessTimerFires;action;NoTurnWhileStopped"
        "who_idle;WhoIdle;invariant;WhoSaysStopped")
    list(GET row 0 slug)
    list(GET row 1 part)
    list(GET row 2 kind)
    list(GET row 3 property)
    tlc_test(tlc_stop_grey_witness_${slug} WStopGrey${part} witnesses/WStopGrey${part}.cfg ${kind} PROPERTY ${property})
endforeach()

# OutOfCredits.tla (models/OutOfCredits.tla): one "Out of credits" bubble while out, nothing said, red, pulsing red
# while it checks, and gone when the credits are back; every property, and its reversed witnesses: a bubble per limit
# (OneBubble), a limit told in the transcript while out (NothingSaidWhileOut), the bubble kept once a turn is answered
# (BubbleOnlyWhileOut), a turn the person did not type opened before the reset time (NothingSentWhileHeld), a limit
# with no time writing over the known reset time (ResetKept, HeldWhileAhead), and a switch of account keeping the old
# account's bubble (AccountNamed) and its hold on starting (BlockedOnlyByItsAccount).
tlc_test(tlc_out_of_credits_spec OutOfCredits OutOfCredits.cfg pass)
tlc_test(tlc_out_of_credits_witness_stack WCreditsStack witnesses/WCreditsStack.cfg invariant PROPERTY BrokenOne)
tlc_test(tlc_out_of_credits_witness_said WCreditsSaid witnesses/WCreditsSaid.cfg invariant PROPERTY BrokenSaid)
tlc_test(tlc_out_of_credits_witness_stays WCreditsStays witnesses/WCreditsStays.cfg invariant PROPERTY BrokenGone)
tlc_test(tlc_out_of_credits_witness_sent WCreditsSent witnesses/WCreditsSent.cfg invariant PROPERTY BrokenSent)
tlc_test(tlc_out_of_credits_witness_reset_lost WCreditsResetLost witnesses/WCreditsResetLost.cfg invariant PROPERTY BrokenKept)
tlc_test(tlc_out_of_credits_witness_reset_unheld WCreditsResetUnheld witnesses/WCreditsResetUnheld.cfg invariant PROPERTY BrokenHeld)
tlc_test(tlc_out_of_credits_witness_switch WCreditsSwitch witnesses/WCreditsSwitch.cfg invariant PROPERTY BrokenSwitch)
tlc_test(tlc_out_of_credits_witness_blocked WCreditsBlocked witnesses/WCreditsBlocked.cfg invariant PROPERTY BrokenBlocked)
tlc_test(tlc_out_of_credits_witness_trying WCreditsTrying witnesses/WCreditsTrying.cfg invariant PROPERTY BrokenTrying)
tlc_test(tlc_out_of_credits_witness_unanswered WCreditsUnanswered witnesses/WCreditsUnanswered.cfg invariant PROPERTY BrokenUnanswered)
# The hold across a restart (the credits book, Studio 2026-12-03): the server before it, which kept the credits in
# memory only, so a restart ended the hold before its reset time (HoldOutlivesRestart).
tlc_test(tlc_out_of_credits_witness_forget WCreditsForget witnesses/WCreditsForget.cfg action PROPERTY HoldOutlivesRestart)
# The check at a switch (Glenn, 2026-12-01; src/sync/credit_checks.h): a check ends (every lookup in flight is
# answered), and its reversed witnesses: a lookup's result for the account the session left painting its bubble
# (BubbleOnItsAccount), the server before the check, which drew nothing until a prompt reached the limit
# (FreshOutIsShown), a lookup that claims nothing painting the bubble (ShownIsKnownOut), and an "out" answer and its
# bubble kept past the reset time (NoBubblePastReset).
tlc_test(tlc_out_of_credits_check_ends OutOfCredits OutOfCreditsLive.cfg pass)
tlc_test(tlc_out_of_credits_witness_stale WCreditsStale witnesses/WCreditsStale.cfg invariant PROPERTY BrokenStale)
tlc_test(tlc_out_of_credits_witness_blind WCreditsBlind witnesses/WCreditsBlind.cfg invariant PROPERTY BrokenBlind)
tlc_test(tlc_out_of_credits_witness_unknown WCreditsUnknown witnesses/WCreditsUnknown.cfg invariant PROPERTY BrokenUnknown)
tlc_test(tlc_out_of_credits_witness_past_reset WCreditsPastReset witnesses/WCreditsPastReset.cfg invariant PROPERTY BrokenPastReset)
# The model limit (Glenn, 2026-12-02): Fable's own limit taken as the account's (NoAccountOutForModel), and a /model to
# another model that kept the limit's hold on the work (HoldOnItsModel).
tlc_test(tlc_out_of_credits_witness_model_out WCreditsModelOut witnesses/WCreditsModelOut.cfg invariant PROPERTY BrokenModelOut)
tlc_test(tlc_out_of_credits_witness_model_kept WCreditsModelKept witnesses/WCreditsModelKept.cfg invariant PROPERTY BrokenModelKept)
# The wait a provider stated with a rate limit (the owner, 2026-11-30): a turn the person did not type opened before it
# passed (NothingSentWhileHeld); what came during it goes once it passes (HeldDeliversAfterWait), and its reversed
# witness, the server that kept it and never sent it.
tlc_test(tlc_out_of_credits_witness_wait_sent WCreditsWaitSent witnesses/WCreditsWaitSent.cfg invariant PROPERTY BrokenWaitSent)
# The person's restart out of credits keeps the credits' hold (OutOfCredits.tla RestartAIWith): the one that lifted it
# sent "Please continue" before the reset.
tlc_test(tlc_out_of_credits_witness_restart_sends WCreditsRestartSends witnesses/WCreditsRestartSends.cfg invariant
         PROPERTY BrokenRestartSends)
tlc_test(tlc_out_of_credits_wait_delivers OutOfCredits OutOfCreditsWaitLive.cfg pass)
tlc_test(tlc_out_of_credits_witness_wait_stuck WCreditsWaitStuck witnesses/WCreditsWaitStuck.cfg liveness)

# QueueFrames.tla (models/QueueFrames.tla): a queue of any length reaching a window in frames (src/sync/pacer.h), with
# every property on two instances, its reversed witnesses (the state sent with no pacer, as main before it; a diff that
# sends a changed queue whole under a pacer that counts runs), and the code's walks (queue_frames_walk) checked against
# it, with the same two faults as walks rejected (no step of the spec reaches their next state: a deadlock).
tlc_test(tlc_queue_frames_spec     QueueFrames MCQueueFrames.cfg    pass NIGHTLY)
tlc_test(tlc_queue_frames_spec_one QueueFrames MCQueueFramesOne.cfg pass NIGHTLY)
tlc_test(tlc_queue_frames_spec_wide QueueFrames MCQueueFramesWide.cfg pass NIGHTLY)
tlc_test(tlc_queue_frames_witness_unpaced WQueueFramesUnpaced witnesses/WQueueFramesUnpaced.cfg invariant
         PROPERTY FrameFits)
tlc_test(tlc_queue_frames_witness_whole   WQueueFramesWhole   witnesses/WQueueFramesWhole.cfg   invariant
         PROPERTY FrameFits)
foreach(seed 1 2 3 4)
    tlc_test(tlc_queue_frames_trace_seed_${seed} QueueFramesTrace QueueFramesTrace.cfg pass
             SIMPLEWALK queue_frames_walk DATA QueueFramesTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault unpaced whole)
    tlc_test(tlc_queue_frames_trace_faulty_${fault}_rejected QueueFramesTrace QueueFramesTrace.cfg deadlock
             SIMPLEWALK queue_frames_walk DATA QueueFramesTraceData SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

# /merge and /close all (models/Merge.tla; docs/merge.md): the spec on three sessions, turns begun again and two server
# restarts, every invariant and BusyNeverWaited; under the server's pass, a merge never waits forever (MergeLive.cfg,
# WaitingEnds); a reversed witness per bug class (a busy session archived without its stop: StoppedBeforeArchived; a
# busy session waited for, the 12-08 design: BusyNeverWaited, and WaitingEnds under fairness; /close all waiting, as
# it did until 2026-12-10: BusyNeverWaited; a busy session left running while its archive waits for held messages,
# from HeldWaitInit (MergeHeldWait.cfg): BusyStopped; the pass before every
# session is archived: CompactAfterAll; a failure that keeps them archived: FailedRestored; a second pass: OnePass; a
# summary pass for /close all: NoPassForCloseAll; a turn before the opening: NoTurnBeforeOpening; the pass's session
# archived by the person bringing archived sessions back: PassArchivedRevivesNothing; a restart that forgets what the
# stop stopped and dropped, so a failure after it gives nothing back, and a /clear that leaves it owed, so a failure
# gives back what the clear took: FailedGivesBack); the hub's walks (merge_walk)
# checked against the spec, and a walk whose stop of a busy session is lost rejected.
tlc_test(tlc_merge Merge Merge.cfg pass)
tlc_test(tlc_merge_live Merge MergeLive.cfg pass)
tlc_test(tlc_merge_held_wait Merge MergeHeldWait.cfg pass)
foreach(witness NoStop:StoppedBeforeArchived Early:CompactAfterAll NoRestore:FailedRestored Twice:OnePass
                ClosePass:NoPassForCloseAll NoHold:NoTurnBeforeOpening Rearchive:LoadedBackStays DropMail:MailKept
                NoDedupe:NoDoubleMail Revive:PassArchivedRevivesNothing Forget:FailedGivesBack
                ClearKeeps:FailedGivesBack)
    string(REPLACE ":" ";" parts ${witness})
    list(GET parts 0 name)
    list(GET parts 1 property)
    string(TOLOWER ${name} lower)
    tlc_test(tlc_merge_witness_${lower} Merge witnesses/WMerge${name}.cfg invariant PROPERTY ${property})
endforeach()
tlc_test(tlc_merge_witness_wait Merge witnesses/WMergeWait.cfg action PROPERTY BusyNeverWaited)
tlc_test(tlc_merge_witness_close_wait Merge witnesses/WMergeCloseWait.cfg action PROPERTY BusyNeverWaited)
tlc_test(tlc_merge_witness_wait_live Merge witnesses/WMergeWaitLive.cfg liveness)
tlc_test(tlc_merge_witness_held_run Merge witnesses/WMergeHeldRun.cfg liveness)
foreach(seed 1 2 3 4 5 6 7 8 9 10 11 12 21 39 52)   # 2 to 7, 11, 12 and 39 walk a crash mid-move
    tlc_test(tlc_merge_trace_seed_${seed} MergeTrace MergeTrace.cfg pass SIMPLEWALK merge_walk
             DATA MergeTraceData SEED ${seed} STEPS 400)
endforeach()
tlc_test(tlc_merge_trace_faulty_nostop_rejected MergeTrace MergeTrace.cfg deadlock
         SIMPLEWALK merge_walk DATA MergeTraceData SEED 2 STEPS 400 FAULTY nostop)

# The stopping window and a second window with a prompt still in flight.
tlc_test(tlc_stop_generation StopGeneration StopGeneration.cfg pass)
tlc_test(tlc_stop_generation_unchecked StopGeneration witnesses/WStopGenerationUnchecked.cfg invariant PROPERTY NoLateSend)
tlc_test(tlc_stop_generation_restamp StopGeneration witnesses/WStopGenerationRestamp.cfg invariant PROPERTY NoLateSend)
tlc_test(tlc_stop_generation_only_while_stopped StopGeneration witnesses/WStopGenerationOnlyWhileStopped.cfg
         invariant PROPERTY NoLateSend)
tlc_test(tlc_stop_generation_volatile StopGeneration witnesses/WStopGenerationVolatile.cfg invariant PROPERTY NoLateSend)
