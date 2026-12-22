# Tests of the driver protocol (src/driver/), with two labels:
#   unit        driver_protocol_test: every message's round trip, the encoder refusing what the decoder refuses (with a
#               property test over random messages), the reader over every chunking, each refusal with its cause,
#               unknown fields and kinds, and the line limit at its edges; logic only (one ctest entry per group, so
#               they run in parallel)
#   functional  driver_conformance_fake_*: the protocol's conformance cases (conformance_test.cpp) against the fake
#               driver, which proves the cases
#   claude_driver driver_conformance_claude_*: the same cases against the Claude driver (drivers/claude) over its
#               scripted query; needs Node and the driver built (npm ci && npm run build in drivers/claude), so it is a
#               label of its own that the claude-driver CI job runs
#   functional  driver_fake_test: the fake driver (nexus-fake-driver, the stand-in for a harness's driver that the
#               server's tests start) as a real child process over pipes, in a working directory of its own

set(warnings ${NEXUS_WARNINGS})

if(APPLE)
    add_test(NAME driver_bus_listener_idle
        COMMAND /usr/bin/python3 "${CMAKE_CURRENT_SOURCE_DIR}/bus_listener_idle.py"
                "${CMAKE_SOURCE_DIR}/drivers/claude/bin/bus/nova-bus")
    set_tests_properties(driver_bus_listener_idle PROPERTIES LABELS functional TIMEOUT 15)
endif()

add_executable(driver_protocol_test protocol_test.cpp)
target_link_libraries(driver_protocol_test PRIVATE nexus_driver)
target_compile_options(driver_protocol_test PRIVATE ${warnings})

# The fake driver is a POSIX program, as nexus-server's drivers are (not built natively on Windows, where nexus-server runs inside WSL2: CMakeLists.txt NEXUS_LINK).
if(NOT WIN32)
    add_executable(nexus_fake_driver fake_driver.cpp)
    target_link_libraries(nexus_fake_driver PRIVATE nexus_mock_provider)
    target_compile_options(nexus_fake_driver PRIVATE ${warnings})
    set_target_properties(nexus_fake_driver PROPERTIES OUTPUT_NAME nexus-fake-driver)

    # The Mock provider (docs/mock.md, "The Mock provider"): its script, its sign-in page and its names.
    add_executable(mock_provider_test mock_provider_test.cpp)
    target_link_libraries(mock_provider_test PRIVATE nexus_mock_provider)
    target_compile_options(mock_provider_test PRIVATE ${warnings})
    add_test(NAME driver_unit_mock_provider COMMAND mock_provider_test)
    set_tests_properties(driver_unit_mock_provider PROPERTIES LABELS unit TIMEOUT 30)
endif()

# Protocol conformance of a driver as a child process (POSIX: posix_spawn and pipes).
if(NOT WIN32)
    add_executable(driver_conformance_test conformance_test.cpp)
    target_link_libraries(driver_conformance_test PRIVATE nexus_driver)
    target_compile_options(driver_conformance_test PRIVATE ${warnings})
    add_dependencies(driver_conformance_test nexus_fake_driver)

    set(conformance_dir "${CMAKE_CURRENT_BINARY_DIR}/conformance")
    file(MAKE_DIRECTORY "${conformance_dir}")
    set(conformance_cases exchange refused not_json order send_while_open eof_while_open
        secret_ask secret_without_server)
    # Steering a turn: only the fake names steer, follow-up and settled (the Claude driver's hello names none yet).
    foreach(case steer_exchange steer_stopped steer_crossed steer_unnamed steer_unopened_turn steer_id_order
                 steer_paused)
        add_test(NAME driver_conformance_fake_${case}
            COMMAND driver_conformance_test ${case} fake $<TARGET_FILE:nexus_fake_driver>
            WORKING_DIRECTORY "${conformance_dir}")
        set_tests_properties(driver_conformance_fake_${case} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()
    foreach(case ${conformance_cases})
        add_test(NAME driver_conformance_fake_${case}
            COMMAND driver_conformance_test ${case} fake $<TARGET_FILE:nexus_fake_driver>
            WORKING_DIRECTORY "${conformance_dir}")
        set_tests_properties(driver_conformance_fake_${case} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()

    find_program(NEXUS_NODE node)
    if(NEXUS_NODE)
        foreach(case ${conformance_cases})
            add_test(NAME driver_conformance_claude_${case}
                COMMAND driver_conformance_test ${case} prompted ${NEXUS_NODE}
                    "${PROJECT_SOURCE_DIR}/drivers/claude/dist/test/fake-main.js" --account conformance
                    --claude /nonexistent/claude
                WORKING_DIRECTORY "${conformance_dir}")
            set_tests_properties(driver_conformance_claude_${case} PROPERTIES LABELS claude_driver TIMEOUT 60)
        endforeach()
    endif()
endif()

# The Claude driver's turns (models/ClaudeDriver.tla), label model: the spec on its two per-commit instances, each in
# a CI shard of its own (SHARD: capped at 80 s, with no Node build); a reversed witness per property, each a bug TLC
# must reject; and the driver's traces, each a behaviour of the spec: its unit tests' and its walk's
# (drivers/claude/test/walk.ts) over several seeds, with five faulty walks rejected, in claude-rest (node: true).
tlc_test(tlc_claude_driver ClaudeDriver MCClaudeDriver.cfg pass WORKERS 4 SHARD)
tlc_test(tlc_claude_driver_secrets ClaudeDriver MCClaudeDriverSecrets.cfg pass WORKERS 4 SHARD)
# Nightly: both settings (model and effort), two turns: 127,240 states, 16 s on four workers in CI; and three turns
# with two secret asks and two setting values (197,452 states, 20 s on eight workers).
tlc_test(tlc_claude_driver_two_settings ClaudeDriver MCClaudeDriverTwo.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_claude_driver_secrets_wide ClaudeDriver MCClaudeDriverSecretsWide.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_claude_driver_witness_answered_resume WDrvAnsweredResume WDrvAnsweredResume.cfg invariant
         PROPERTY AnsweredResume)
tlc_test(tlc_claude_driver_witness_done_left_open WDrvDoneLeftOpen WDrvDoneLeftOpen.cfg invariant PROPERTY OneDone)
tlc_test(tlc_claude_driver_witness_apply_during_interrupt WDrvApplyDuringInterrupt WDrvApplyDuringInterrupt.cfg
         invariant PROPERTY StopNeverLater)
tlc_test(tlc_claude_driver_witness_ask_blocks_stop WDrvAskBlocksStop WDrvAskBlocksStop.cfg invariant
         PROPERTY AskOnlyRunning)
tlc_test(tlc_claude_driver_witness_refusal_in_block WDrvRefusalInBlock WDrvRefusalInBlock.cfg action
         PROPERTY NoDoneInBlock)
tlc_test(tlc_claude_driver_witness_ask_without_secrets WDrvAskWithoutSecrets WDrvAskWithoutSecrets.cfg action
         PROPERTY AskGate)
tlc_test(tlc_claude_driver_witness_two_asks_open WDrvTwoAsksOpen WDrvTwoAsksOpen.cfg action PROPERTY AskGate)
tlc_test(tlc_claude_driver_witness_stale_secret WDrvStaleSecret WDrvStaleSecret.cfg action PROPERTY SecretMatchesAsk)
tlc_test(tlc_claude_driver_witness_lost_start_settings WDrvLostStartSettings WDrvLostStartSettings.cfg action
         PROPERTY SettingsNeverChangeOpen)
tlc_test(tlc_claude_driver_witness_stop_drops_settings WDrvStopDropsSettings WDrvStopDropsSettings.cfg action
         PROPERTY SettingsFromNextSend)
tlc_test(tlc_claude_driver_witness_early_stop_ignored WDrvEarlyStopIgnored WDrvEarlyStopIgnored.cfg action
         PROPERTY StopEndsWhatRuns)
tlc_test(tlc_claude_driver_witness_stop_latched WDrvStopLatched WDrvStopLatched.cfg action PROPERTY NoLatchedStop)
tlc_test(tlc_claude_driver_witness_stopped_lost_hangs WDrvStoppedLostHangs WDrvStoppedLostHangs.cfg liveness)
tlc_test(tlc_claude_driver_witness_bus_while_stopping WDrvBusWhileStopping WDrvBusWhileStopping.cfg action
         PROPERTY BusGate)
tlc_test(tlc_claude_driver_witness_bus_after_end WDrvBusAfterEnd WDrvBusAfterEnd.cfg action PROPERTY BusGate)
tlc_test(tlc_claude_driver_witness_wake_in_turn WDrvWakeInTurn WDrvWakeInTurn.cfg action PROPERTY WakeGate)
# The other way round: the spec sends from a turn the harness began itself, which the driver before it refused.
tlc_test(tlc_claude_driver_witness_bus_only_in_turn WDrvBusOnlyInTurn WDrvBusOnlyInTurn.cfg invariant
         PROPERTY OnlyInTurn)
tlc_test(tlc_claude_driver_trace_unit ClaudeDriverTrace ClaudeDriverTrace.cfg pass DRIVERTESTS)
foreach(seed 1 2 3 4)
    tlc_test(tlc_claude_driver_trace_seed_${seed} ClaudeDriverTrace ClaudeDriverTrace.cfg pass DRIVERWALK
             SEED ${seed} STEPS 600)
endforeach()
# The binding can fail: a driver that drops a stopped turn's settings (seed 1 stops a turn that carries settings), one
# whose refusal leaves a text block open (seed 14 refuses mid-block), one that keeps a stop for a later turn, one
# that writes ask-secret without a server line naming secrets, and one that writes bus-send while its turn is stopped
# (seed 2 sends while stopping).
tlc_test(tlc_claude_driver_trace_faulty_settings_rejected ClaudeDriverTrace ClaudeDriverTrace.cfg invariant
         PROPERTY TraceMatches DRIVERWALK SEED 1 STEPS 600 FAULTY settings)
tlc_test(tlc_claude_driver_trace_faulty_refusal_rejected ClaudeDriverTrace ClaudeDriverTrace.cfg invariant
         PROPERTY TraceMatches DRIVERWALK SEED 14 STEPS 600 FAULTY refusal)
tlc_test(tlc_claude_driver_trace_faulty_latch_rejected ClaudeDriverTrace ClaudeDriverTrace.cfg invariant
         PROPERTY TraceMatches DRIVERWALK SEED 2 STEPS 600 FAULTY latch)
tlc_test(tlc_claude_driver_trace_faulty_secret_rejected ClaudeDriverTrace ClaudeDriverTrace.cfg invariant
         PROPERTY TraceMatches DRIVERWALK SEED 1 STEPS 600 FAULTY secret)
tlc_test(tlc_claude_driver_trace_faulty_bus_rejected ClaudeDriverTrace ClaudeDriverTrace.cfg invariant
         PROPERTY TraceMatches DRIVERWALK SEED 2 STEPS 600 FAULTY bus)

# Steering a turn (models/Steering.tla, docs/driver-protocol.md "Steering a turn"). All label model, which CI runs
# nightly only (the model shard supervisor-rest takes tlc_supervisor_*; tests/server builds steering_walk with
# supervisor_walk), none per pull request: the spec on two small instances within the 60 s cap (Steering.cfg,
# SteeringThree.cfg) and on every set of features (SteeringWide.cfg, SteeringWideRest.cfg; model_nightly); a reversed
# witness per property, each a planted bug TLC must reject; and the traces of steering_walk (the server's real
# supervisor and the driver's real side, src/driver/steering.h, over encoded lines) over several seeds, each a behaviour
# of the spec, with planted faults of either side rejected. The sanitizer jobs run steering_walk itself per pull request
# (.github/workflows/ci.yml).
if(NEXUS_SERVER_PARTS)
    add_executable(steering_walk steering_walk.cpp)
    target_link_libraries(steering_walk PRIVATE nexus_supervisor)
    target_compile_options(steering_walk PRIVATE ${warnings})
    add_dependencies(model_checks steering_walk)
endif()
tlc_test(tlc_supervisor_steering Steering Steering.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_steering_three Steering SteeringThree.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_supervisor_steering_wide Steering SteeringWide.cfg pass WORKERS 8 NIGHTLY)
tlc_test(tlc_supervisor_steering_wide_rest Steering SteeringWideRest.cfg pass WORKERS 8 NIGHTLY)
foreach(witness Twice:invariant:AtMostOnce Drop:invariant:NeverLost EarlyFollow:action:FollowAtRunEnd
                Silent:invariant:ViewMatches Unnamed:invariant:NamedOnly Stale:invariant:AtMostOnce
                SettleEarly:action:SettleEmpty SendAtSettled:invariant:DriverKeptRules Unbounded:invariant:InTurnFits
                Lifetime:action:RoomTakesIt Loop:liveness:)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 expect)
    list(GET parts 2 property)
    string(TOLOWER "${fault}" lower)
    if(property)
        tlc_test(tlc_supervisor_steering_witness_${lower} Steering witnesses/WSteer${fault}.cfg ${expect}
                 PROPERTY ${property})
    else()
        tlc_test(tlc_supervisor_steering_witness_${lower} Steering witnesses/WSteer${fault}.cfg ${expect})
    endif()
endforeach()
# A turn's stop, end to end (models/TurnStop.tla): the spec on a queue of two, and a reversed witness per property, each
# one of the failures of 2026-11-29 planted for TLC to reject: a stop that never reaches the server (keylost), a tool
# command in a group of its own outliving the stopped turn (toolsurvives), the driver then waiting without bound for
# the harness's output the tool holds (pipeheld), and a stop that keeps the queued prompts (Glenn, 2026-12-10: "stop
# clears queued prompts", superseding the witness of a stop that discarded them);
# and of 2026-11-30: a turn that ends before the harness answers a message written into it (endsunanswered), and a
# refused message delivered by an interrupt that ends the harness's sub-agents (interruptkills).
tlc_test(tlc_turn_stop TurnStop TurnStop.cfg pass)
# The same on a harness that queues prompts (Antigravity: Queues), and its witness of 2026-12-02: once the turn's own
# prompt is answered, a message held in the driver while a prompt written into the turn still runs, which agy keeps open
# for as long as its sub-agents run (heldbehindagents).
tlc_test(tlc_turn_stop_queues TurnStop TurnStopQueues.cfg pass)
foreach(witness KeyLost:liveness:StopHonoured ToolSurvives:invariant:StopEndsTools PipeHeld:invariant:StopIsClean
                StopKeepsQueue:action:StopClearsQueue HeldToEnd:invariant:NotHeldAtBoundary
                LosesOnStop:invariant:DeliveredOnce EndsUnanswered:invariant:DeliveredOnce
                InterruptKills:invariant:KeepsAgents
                HeldBehindAgents:invariant:NotHeldBehindAgents
                SteerDuringTool:action:NoSteerDuringQueueTool)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 expect)
    list(GET parts 2 property)
    string(TOLOWER "${fault}" lower)
    tlc_test(tlc_turn_stop_witness_${lower} TurnStop witnesses/WTurn${fault}.cfg ${expect} PROPERTY ${property})
endforeach()
# The binding: the rpc driver's own walk (drivers/rpc/turn_walk.py: serve, Turn and Codex's backend over a fake Codex
# app server, the server's rules for a turn, a steer and a stop, and the person), each seed's trace checked against
# TurnStop.tla (TurnStopTrace.tla); and a fault each shown rejected: a driver that ends the turn without waiting for
# the harness's answers (ends-unanswered: Finish cannot be taken, a deadlock), one that delivers a refused message by
# interrupting the turn (interrupt-kills) and one that leaves a tool command's own group running (tool-survives).
# Seeds above 100 walk Antigravity's backend (turn_walk.py; TurnStop.tla Queues).
foreach(seed 1 2 3 4 101 102 103 104)
    tlc_test(tlc_turn_stop_trace_seed_${seed} TurnStopTrace TurnStopTrace.cfg pass PYWALK PYSCRIPT turn_walk.py
             DATA TurnStopTraceData SEED ${seed} STEPS 600)
endforeach()
tlc_test(tlc_turn_stop_trace_faulty_ends-unanswered_rejected TurnStopTrace TurnStopTrace.cfg deadlock PYWALK
         PYSCRIPT turn_walk.py DATA TurnStopTraceData SEED 1 STEPS 600 FAULTY ends-unanswered)
# held-behind-agents walks Antigravity: the driver before 2026-12-02, which held a message once the turn's own
# prompt was answered though one written into the turn still ran.
foreach(fault interrupt-kills tool-survives held-behind-agents steer-during-tool)
    tlc_test(tlc_turn_stop_trace_faulty_${fault}_rejected TurnStopTrace TurnStopTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT turn_walk.py DATA TurnStopTraceData SEED 1 STEPS 600
             FAULTY ${fault})
endforeach()
# The trace checks run tests/model/tlc.cmake with steering_walk as its WALK (its arguments: SEED, STEPS, and the mode
# in AIS's place), as tlc_test does for the walks it names.
function(steering_trace_test name seed steps mode expect)
    if(NOT NEXUS_SERVER_PARTS)
        return()
    endif()
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${PROJECT_SOURCE_DIR}/models
             -DMODULE=SteeringTrace -DCFG=SteeringTrace.cfg -DEXPECT=${expect} -DWORKERS=2 -DCAP=60
             -DWALK=$<TARGET_FILE:steering_walk> -DDATA=SteeringTraceData -DSEED=${seed} -DSTEPS=${steps}
             -DAIS=${mode})
    if(ARGN)
        list(APPEND defs -DPROPERTY=${ARGN})
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/tests/model/tlc.cmake)
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 90 PROCESSORS 2)
endfunction()
# Seeds below 1000 name all three features; 1000 to 1003 name the other sets (nothing, settled only, steer and settled,
# follow-up and settled).
foreach(seed RANGE 1 20)
    steering_trace_test(tlc_supervisor_steering_trace_seed_${seed} ${seed} 2000 ok pass)
endforeach()
foreach(seed 1000 1001 1002 1003)
    steering_trace_test(tlc_supervisor_steering_trace_seed_${seed} ${seed} 2000 ok pass)
endforeach()
steering_trace_test(tlc_supervisor_steering_trace_faulty_silent_rejected 4 600 silent invariant TraceMatches)
steering_trace_test(tlc_supervisor_steering_trace_faulty_early_follow_rejected 4 600 early-follow invariant
                    TraceMatches)
# A server that writes into a turn after reading its settled (Supervisor::into without its settled check).
steering_trace_test(tlc_supervisor_steering_trace_faulty_write_settled_rejected 1 2000 write-settled invariant
                    TraceMatches)
# The child agents an rpc driver counts (models/RpcChildAgents.tla, backends.CodexAgents, GrokAgents, MuseAgents,
# AntigravityAgents): the spec per commit on a harness that reaps its host at every turn's end and on one that keeps
# it for its agents (kept), their wider instances nightly, and a reversed witness each for the driver before it, which
# wrote zero only when the parent's turn completed, and which never saw Codex 0.16x's subAgentActivity starts.
# drivers/rpc/test_driver.py (CodexAgentCount, test_codex_reports_*) holds the driver to the same behaviours.
tlc_test(tlc_rpc_child_agents RpcChildAgents RpcChildAgents.cfg pass)
tlc_test(tlc_rpc_child_agents_kept RpcChildAgents RpcChildAgentsKept.cfg pass NIGHTLY)
tlc_test(tlc_rpc_child_agents_wide RpcChildAgents RpcChildAgentsWide.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_rpc_child_agents_kept_wide RpcChildAgents RpcChildAgentsKeptWide.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_rpc_child_agents_witness_zero_on_success WRpcZeroOnSuccess WRpcZeroOnSuccess.cfg invariant
         PROPERTY ZeroWhenIdle)
tlc_test(tlc_rpc_child_agents_witness_blind WRpcBlind WRpcBlind.cfg invariant PROPERTY NeverUnder)
# Antigravity's host parked at a turn that ends well (driver.PARKS; agy reports every load into a new process as a
# server restart): reversed witnesses for the driver before it, which reaped it at every turn's end (and #554's, which
# only changed how), and for a park that leaves the turn's count standing.
tlc_test(tlc_rpc_child_agents_witness_park_reap WRpcParkReap WRpcParkReap.cfg invariant PROPERTY NoFalseRestart)
tlc_test(tlc_rpc_child_agents_witness_park_stale WRpcParkStale WRpcParkStale.cfg invariant PROPERTY ZeroWhenIdle)
# A parked host that still ends (a stop, a failure, its own work) and the next turn's load in a new process, which agy
# tells the AI was a server restart: the driver's note says there was none and why (backends.reload_note). A reversed
# witness for the driver before the note.
tlc_test(tlc_rpc_child_agents_witness_no_note WRpcNoNote WRpcNoNote.cfg invariant PROPERTY NoFalseNotice)
tlc_test(tlc_rpc_child_agents_witness_stale_kill WRpcStaleKill WRpcStaleKill.cfg invariant PROPERTY NoPhantomEnded)
# A sub-agent Antigravity reports running with no step for child_stall_ms is no pip (Stall, CountIsLive): a reversed
# witness for the driver before it, which counted it live.
tlc_test(tlc_rpc_child_agents_witness_stall_counted WRpcStallCounted WRpcStallCounted.cfg invariant
         PROPERTY CountIsLive)
# Muse's spawn calls (CallStart, CallEnd, ReadCall): a spawn call that fails stalls the one waiting item it made, and
# never another call's (OwnChildOnly); off a harness that parks only a waiting agent is ever stalled (StalledWaits).
# Per commit: two calls of one task name; one call beside an agent it did not make. Nightly (their temporal property
# takes minutes): two task names; two turns; three calls of one name. A reversed witness each for the driver that tied
# no calls (a refused call stalled the healthy child of the admitted call beside it) and the one that tied only calls
# open at once (a child's item late inside a later call of its name).
tlc_test(tlc_rpc_child_agents_spawn RpcChildAgents RpcChildAgentsSpawn.cfg pass)
tlc_test(tlc_rpc_child_agents_spawn_pair RpcChildAgents RpcChildAgentsSpawnPair.cfg pass)
tlc_test(tlc_rpc_child_agents_spawn_names RpcChildAgents RpcChildAgentsSpawnNames.cfg pass NIGHTLY)
tlc_test(tlc_rpc_child_agents_spawn_turns RpcChildAgents RpcChildAgentsSpawnTurns.cfg pass NIGHTLY)
tlc_test(tlc_rpc_child_agents_spawn_three RpcChildAgents RpcChildAgentsSpawnThree.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_rpc_child_agents_witness_spawn_untied WRpcSpawnUntied WRpcSpawnUntied.cfg invariant
         PROPERTY OwnChildOnly)
tlc_test(tlc_rpc_child_agents_witness_spawn_forgot WRpcSpawnForgot WRpcSpawnForgot.cfg invariant
         PROPERTY OwnChildOnly)
# The binding: the rpc driver's own walk (drivers/rpc/child_agents_walk.py: serve, Turn and each harness's backend and
# tracker over a fake harness, the server's rules for a send, a stop and the driver's exit, and the driver's crash),
# each seed's trace checked against RpcChildAgents.tla (RpcChildAgentsTrace.tla): seed 1 walks Codex, 2 Grok, 3 Muse
# and 4 Antigravity, and 7 and 11 Muse again (its spawn calls: tied, failed, and their children's items). And a fault
# each shown rejected: the driver that wrote zero only when the parent's turn completed (zero-on-success), the one that
# never saw an agent's start (blind), the one that reaped Antigravity's host at every turn's end (park-reap, walked on
# Antigravity's seed), and, on Muse's seed, the one that tied no spawn calls (untied) and the one that brought a
# stalled item back at any report of it, changed or not (revive).
foreach(seed 1 2 3 4 7 11)
    tlc_test(tlc_rpc_child_agents_trace_seed_${seed} RpcChildAgentsTrace RpcChildAgentsTrace.cfg pass PYWALK
             PYSCRIPT child_agents_walk.py DATA RpcChildAgentsTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault zero-on-success blind)
    tlc_test(tlc_rpc_child_agents_trace_faulty_${fault}_rejected RpcChildAgentsTrace RpcChildAgentsTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT child_agents_walk.py DATA RpcChildAgentsTraceData SEED 1 STEPS 600
             FAULTY ${fault})
endforeach()
tlc_test(tlc_rpc_child_agents_trace_faulty_park-reap_rejected RpcChildAgentsTrace RpcChildAgentsTrace.cfg invariant
         PROPERTY TraceMatches PYWALK PYSCRIPT child_agents_walk.py DATA RpcChildAgentsTraceData SEED 4 STEPS 600
         FAULTY park-reap)
# And the driver before the note, on Antigravity's seed: its first new host after a stop or failure has a send the
# spec cannot take (the note owed and not given).
tlc_test(tlc_rpc_child_agents_trace_faulty_no-note_rejected RpcChildAgentsTrace RpcChildAgentsTrace.cfg deadlock
         PYWALK PYSCRIPT child_agents_walk.py DATA RpcChildAgentsTraceData SEED 4 STEPS 600 FAULTY no-note)
tlc_test(tlc_rpc_child_agents_trace_faulty_ignore-kill_rejected RpcChildAgentsTrace RpcChildAgentsTrace.cfg invariant
         PROPERTY TraceMatches PYWALK PYSCRIPT child_agents_walk.py DATA RpcChildAgentsTraceData SEED 4 STEPS 600
         FAULTY ignore-kill)
tlc_test(tlc_rpc_child_agents_trace_faulty_stall-counted_rejected RpcChildAgentsTrace RpcChildAgentsTrace.cfg invariant
         PROPERTY TraceMatches PYWALK PYSCRIPT child_agents_walk.py DATA RpcChildAgentsTraceData SEED 4 STEPS 600
         FAULTY stall-counted)
foreach(fault untied revive)
    tlc_test(tlc_rpc_child_agents_trace_faulty_${fault}_rejected RpcChildAgentsTrace RpcChildAgentsTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT child_agents_walk.py DATA RpcChildAgentsTraceData SEED 3 STEPS 600
             FAULTY ${fault})
endforeach()
# A Grok AI's child batch (models/GrokChildBatch.tla; drivers/rpc/nexus_rpc/grok_batch.py, nexus_child_batch): the
# spec per commit, and a reversed witness for each fault of 2026-12-14: the driver before the batch ledger, whose
# restart wiped every batch (restart-wipes), the child session/new the harness refused for its params (malformed), a
# restore that leaves the old driver's children running (no-sweep), and the driver that told the children of a turn
# ended in an error "conversation cleared" (cleared-reason). The binding: the driver's own walk
# (drivers/rpc/grok_batch_walk.py) checked against the spec (GrokChildBatchTrace.tla), and each planted fault shown
# rejected (cancel-unstarted: the runner whose cancel promoted a queued task and started no child for it, which this
# check found). drivers/rpc/test_grok_batch.py holds the code to the same behaviours.
tlc_test(tlc_grok_child_batch GrokChildBatch GrokChildBatch.cfg pass)
tlc_test(tlc_grok_child_batch_witness_restart_wipes WGrokBatchRestartWipes witnesses/WGrokBatchRestartWipes.cfg
         invariant PROPERTY NoSilentLoss)
tlc_test(tlc_grok_child_batch_witness_malformed_session WGrokBatchMalformedSession
         witnesses/WGrokBatchMalformedSession.cfg invariant PROPERTY WorkersCanRun)
tlc_test(tlc_grok_child_batch_witness_no_sweep WGrokBatchNoSweep witnesses/WGrokBatchNoSweep.cfg invariant
         PROPERTY NoOrphanChild)
tlc_test(tlc_grok_child_batch_witness_cleared_reason WGrokBatchClearedReason witnesses/WGrokBatchClearedReason.cfg
         invariant PROPERTY ReasonIsCause)
# The runner before 2026-12-17, which finished a task whatever ended its child's turn: a turn Grok cancelled over one
# refused call was "finished" with only the child's opening plan (finish-any-stop).
tlc_test(tlc_grok_child_batch_witness_finish_any_stop WGrokBatchFinishAnyStop witnesses/WGrokBatchFinishAnyStop.cfg
         invariant PROPERTY FinishedOnlyOnEndTurn)
foreach(seed 1 2 3 4)
    tlc_test(tlc_grok_child_batch_trace_seed_${seed} GrokChildBatchTrace GrokChildBatchTrace.cfg pass PYWALK
             PYSCRIPT grok_batch_walk.py DATA GrokChildBatchTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault no-persist silent-refuse clear-reason no-sweep malformed cancel-unstarted finish-any-stop)
    tlc_test(tlc_grok_child_batch_trace_faulty_${fault}_rejected GrokChildBatchTrace GrokChildBatchTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT grok_batch_walk.py DATA GrokChildBatchTraceData SEED 1 STEPS 600
             FAULTY ${fault})
endforeach()
# The same batch on the REAL grok binary (drivers/rpc/grok_real_acceptance.py), labels functional and grok_real: the
# real rpc driver and its parent Grok submit 8 project_shell tasks and every one must finish with its file written, and
# workers whose served tools omit project_shell must each be refused with "nexus refused", never finished (Johnny,
# 2026-12-17: two days of workers that did nothing while every fixture test passed; PR #2084). Real model calls on a
# copy of a signed-in Grok account's login, so never in CI (where no test may skip, .github/ctest.sh): only in a build
# configured with -DNEXUS_GROK_REAL=ON, on a machine with a grok binary and a signed-in account (exit 77, skipped,
# without them). About a minute on the Studio.
option(NEXUS_GROK_REAL "Register grok_real_acceptance: Grok child workers on the real grok binary (real model calls)"
       OFF)
if(NEXUS_GROK_REAL AND NOT WIN32)
    find_program(NEXUS_PYTHON3 python3 REQUIRED)
    add_test(NAME driver_functional_grok_real_child_batch
        COMMAND "${NEXUS_PYTHON3}" "${PROJECT_SOURCE_DIR}/drivers/rpc/grok_real_acceptance.py"
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/drivers/rpc")
    set_tests_properties(driver_functional_grok_real_child_batch PROPERTIES LABELS "functional;grok_real"
        TIMEOUT 2100 SKIP_RETURN_CODE 77 RUN_SERIAL TRUE)
endif()
# A Codex AI's background programs (models/CodexPrograms.tla, backends.codex_programs, Turn.program): a command counts
# only once its exec_command call returned with it running, never one that ends within its call (Glenn, 2026-12-01:
# "phantom flashes of cells in the knight rider bar for a few frames"). The spec per commit, two threads and two
# commands on one; a reversed witness for the driver before it, which counted every command from its item/started;
# and the binding, the driver's own walk (drivers/rpc/codex_programs_walk.py), its fault shown rejected.
# drivers/rpc/test_driver.py (test_codex_counts_no_command_that_ends_within_its_call) holds the driver to the same.
tlc_test(tlc_rpc_codex_programs CodexPrograms CodexPrograms.cfg pass)
tlc_test(tlc_rpc_codex_programs_two CodexPrograms CodexProgramsTwo.cfg pass)
tlc_test(tlc_rpc_codex_programs_witness_at_start WCodexProgramsAtStart WCodexProgramsAtStart.cfg invariant
         PROPERTY ForegroundNeverCounted)
foreach(seed 1 2 3 4)
    tlc_test(tlc_rpc_codex_programs_trace_seed_${seed} CodexProgramsTrace CodexProgramsTrace.cfg pass PYWALK
             PYSCRIPT codex_programs_walk.py DATA CodexProgramsTraceData SEED ${seed} STEPS 150)
endforeach()
tlc_test(tlc_rpc_codex_programs_trace_faulty_at_start_rejected CodexProgramsTrace CodexProgramsTrace.cfg invariant
         PROPERTY TraceMatches PYWALK PYSCRIPT codex_programs_walk.py DATA CodexProgramsTraceData SEED 1 STEPS 150
         FAULTY at-start)
# A Muse AI's sub-agent roster across host restarts (models/MuseRoster.tla, backends.muse_sweep, muse_recovered): the
# spec per commit, a reversed witness each for the driver before it, which closed nothing at a host's start (the root
# slots Aurora's spawns were refused for on 2026-11-30), and for one that closes only the rows already
# recoveryPending; and the binding, the driver's own walk (drivers/rpc/muse_roster_walk.py) over Muse's roster as
# Muse 1.4.25 keeps it, each fault shown rejected. drivers/rpc/test_muse_roster.py holds the driver to the same.
tlc_test(tlc_rpc_muse_roster MuseRoster MuseRoster.cfg pass)
tlc_test(tlc_rpc_muse_roster_witness_no_sweep WMuseNoSweep WMuseNoSweep.cfg invariant PROPERTY SlotsAreLive)
tlc_test(tlc_rpc_muse_roster_witness_pending_only WMusePendingOnly WMusePendingOnly.cfg invariant
         PROPERTY StatusResolves)
foreach(seed 1 2 3)
    tlc_test(tlc_rpc_muse_roster_trace_seed_${seed} MuseRosterTrace MuseRosterTrace.cfg pass PYWALK
             PYSCRIPT muse_roster_walk.py DATA MuseRosterTraceData SEED ${seed} STEPS 600)
endforeach()
foreach(fault no-sweep pending-only)
    tlc_test(tlc_rpc_muse_roster_trace_faulty_${fault}_rejected MuseRosterTrace MuseRosterTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT muse_roster_walk.py DATA MuseRosterTraceData SEED 1 STEPS 600
             FAULTY ${fault})
endforeach()
# Codex's actual goal RPC reader, pending mutations, and ordinary/autonomous turn handoff.
tlc_test(tlc_codex_goal_driver_spec CodexGoalDriver CodexGoalDriver.cfg pass)
foreach(seed 1 2 3)
    tlc_test(tlc_codex_goal_driver_seed_${seed} CodexGoalDriverTrace CodexGoalDriverTrace.cfg pass
             PYWALK PYSCRIPT codex_goal_walk.py DATA CodexGoalDriverTraceData SEED ${seed} STEPS 120)
endforeach()
foreach(fault flight stale native fallback)
    tlc_test(tlc_codex_goal_driver_faulty_${fault}_rejected CodexGoalDriverTrace CodexGoalDriverTrace.cfg
             invariant PROPERTY TraceMatches PYWALK PYSCRIPT codex_goal_walk.py DATA CodexGoalDriverTraceData
             SEED 1 STEPS 120 FAULTY ${fault})
endforeach()

# The AI's connection to its Nexus tools across a harness's forfeit or a connection ended with no notice
# (models/ToolLink.tla; drivers/rpc/nexus_rpc/tool_link.py, driver.Rpc.read, driver.Turn.run,
# project_tools.serve_connection): Muse forfeits the tools when a call passes its deadline and reconnects only when
# told; the driver tells it, asks again after a refusal, and replaces a host whose tools stay down at the next turn. Any
# harness may end its connection and say nothing: with none left open the driver tells Muse to reconnect, and replaces
# any other harness's host at the next turn. The spec per commit, for Muse (Tell) and for a harness it cannot tell; a
# reversed witness for the driver before it, which read past every forfeit (Known: a Muse AI's tools were closed for
# hours on 2026-12-01), for one that takes any answer as the latest's, and for the driver before 2026-12-03, which
# passed over a connection ended with no notice; and the binding, the driver's own walk (drivers/rpc/tool_link_walk.py:
# odd seeds Muse, even seeds Grok), each fault shown rejected.
tlc_test(tlc_rpc_tool_link ToolLink ToolLink.cfg pass)
tlc_test(tlc_rpc_tool_link_no_tell ToolLink ToolLinkNoTell.cfg pass)
tlc_test(tlc_rpc_tool_link_witness_deaf WToolLinkDeaf WToolLinkDeaf.cfg invariant PROPERTY Known)
tlc_test(tlc_rpc_tool_link_witness_stale WToolLinkStale WToolLinkStale.cfg invariant PROPERTY Known)
tlc_test(tlc_rpc_tool_link_witness_silent WToolLinkSilent WToolLinkSilent.cfg invariant PROPERTY Known)
foreach(seed 1 2 3 4)
    tlc_test(tlc_rpc_tool_link_trace_seed_${seed} ToolLinkTrace ToolLinkTrace.cfg pass PYWALK
             PYSCRIPT tool_link_walk.py DATA ToolLinkTraceData SEED ${seed} STEPS 150)
endforeach()
foreach(fault deaf stale silent)
    tlc_test(tlc_rpc_tool_link_trace_faulty_${fault}_rejected ToolLinkTrace ToolLinkTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT tool_link_walk.py DATA ToolLinkTraceData SEED 1 STEPS 150
             FAULTY ${fault})
endforeach()
tlc_test(tlc_rpc_tool_link_trace_faulty_silent_no_tell_rejected ToolLinkTrace ToolLinkTrace.cfg invariant
         PROPERTY TraceMatches PYWALK PYSCRIPT tool_link_walk.py DATA ToolLinkTraceData SEED 2 STEPS 150 FAULTY silent)
# The enrollment helper's journal (models/EnrollJournal.tla; drivers/rpc/nexus_rpc/enroll.py prepare, recover,
# sweep_stages, Login.commit): a sign-in the person never finishes, cancels, or that a kill cuts anywhere leaves the
# account's login as it was, no stage behind, and a later sign-in that works. The spec per commit; a reversed witness
# per rule (the helper before 2026-12-01, which swept no stage a killed helper left; an abandon that keeps the record;
# a promote that does not compare the account's login with the record's); and the binding, the helper's own walk
# (drivers/rpc/enroll_walk.py, over a real directory), each fault of the code shown rejected (a deadlock: no step).
tlc_test(tlc_enroll_journal_spec EnrollJournal EnrollJournal.cfg pass)
# The Muse checking phase, including recovery on a later sign-in. Reversing the retry rule
# repeats the subscription check in a single helper, even with the provider unavailable.
tlc_test(tlc_enroll_journal_muse_grant MuseGrantTrace MuseGrantTrace.cfg pass
         PYWALK PYSCRIPT muse_grant_walk.py DATA MuseGrantTraceData SEED 1 STEPS 3)
tlc_test(tlc_enroll_journal_muse_grant_retry MuseGrantTrace MuseGrantTrace.cfg invariant
         PROPERTY SingleCheck PYWALK PYSCRIPT muse_grant_walk.py DATA MuseGrantTraceData SEED 1 STEPS 3 FAULTY retry)
tlc_test(tlc_enroll_journal_witness_no_sweep EnrollJournal witnesses/WEnrollNoSweep.cfg invariant
         PROPERTY NoStageLeak)
tlc_test(tlc_enroll_journal_witness_keep_pending EnrollJournal witnesses/WEnrollKeepPending.cfg invariant
         PROPERTY PendingResolved)
tlc_test(tlc_enroll_journal_witness_unchecked EnrollJournal witnesses/WEnrollUnchecked.cfg action
         PROPERTY NeverOverwriteNewer)
# 60 steps (about 140 records) keep each check under 5 s; every step kind but a refused publish shows up across the
# three seeds. Each fault's seed is one whose walk reaches the faulty code (seed 6 abandons a record twice).
foreach(seed 1 2 3)
    tlc_test(tlc_enroll_journal_trace_seed_${seed} EnrollJournalTrace EnrollJournalTrace.cfg pass PYWALK
             PYSCRIPT enroll_walk.py DATA EnrollJournalTraceData SEED ${seed} STEPS 60)
endforeach()
foreach(row "no-sweep;1" "keep-pending;6")
    list(GET row 0 fault)
    list(GET row 1 seed)
    string(REPLACE "-" "_" name "${fault}")
    tlc_test(tlc_enroll_journal_trace_faulty_${name}_rejected EnrollJournalTrace EnrollJournalTrace.cfg deadlock
             PYWALK PYSCRIPT enroll_walk.py DATA EnrollJournalTraceData SEED ${seed} STEPS 60 FAULTY ${fault})
endforeach()
# nexus_ssh's jobs (models/SshJob.tla, broker_tools JOB_SCRIPT, job_command, job_reply): a run is a job on the machine
# that outlives its call, whose exit code comes home on the run or a later wait (Johnny, 2026-12-01: "Comfort is
# trusting the next minute. I do not, when the minute is a build."). The spec per commit; a reversed witness for the
# code before it, whose call was the command (attached), for a cleaner that removes an exit no call brought home, and
# for an out file with no cap (uncapped, re-23a887a4: a job reading its own output filled vision's disk);
# and the binding, the walk (drivers/rpc/ssh_job_walk.py) running the real script under /bin/sh, each fault shown
# rejected. Named tlc_ssh_job_ (not tlc_rpc_): the walk's calls given up take real time, so it is a shard of its own
# (.github/model-shards.txt ssh-job). drivers/rpc/test_git_grant.py SshJobs holds the driver's side to the same.
tlc_test(tlc_ssh_job_spec SshJob SshJob.cfg pass)
tlc_test(tlc_ssh_job_witness_attached WSshJobAttached WSshJobAttached.cfg invariant PROPERTY EndsOnlyByItself)
tlc_test(tlc_ssh_job_witness_prune_exited WSshJobPruneExited WSshJobPruneExited.cfg invariant PROPERTY ExitNeverLost)
tlc_test(tlc_ssh_job_witness_uncapped WSshJobUncapped WSshJobUncapped.cfg invariant PROPERTY OutBounded)
foreach(seed 1 2 3)
    tlc_test(tlc_ssh_job_trace_seed_${seed} SshJobTrace SshJobTrace.cfg pass PYWALK
             PYSCRIPT ssh_job_walk.py DATA SshJobTraceData SEED ${seed} STEPS 150)
endforeach()
foreach(fault attached prune-exited uncapped)
    tlc_test(tlc_ssh_job_trace_faulty_${fault}_rejected SshJobTrace SshJobTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT ssh_job_walk.py DATA SshJobTraceData SEED 1 STEPS 150
             FAULTY ${fault})
endforeach()
# A Muse AI's sub-agent slots (models/SpawnSlots.tla; drivers/rpc/nexus_rpc/spawn_slots.py, backends.muse_slots,
# muse_owed): a refused spawn is answered in the turn with who holds the slots, and once one frees the AI is told, in
# the running turn or at its next one, so it never polls. The spec per commit; a reversed witness for the driver
# before it, which read past root_capacity_exhausted (Known), for one that drops the line when a slot frees between
# turns, and for one that keeps a child Muse answered target_missing among the holders (DisownedNotHeld); and the
# binding, the driver's own walk (drivers/rpc/spawn_slots_walk.py), each fault shown rejected. The stuck session: the
# AI is told once a host, and only when a spawn of its own failed there with Muse's admission conflict (SaidOnce,
# SaidOnSight, StuckKnown, StuckTold); a reversed witness for the driver that says it at every such failure (twice) and
# for the one that owed it from its read of the session's log, with no failure seen (unseen), each walked too.
tlc_test(tlc_rpc_spawn_slots SpawnSlots SpawnSlots.cfg pass)
tlc_test(tlc_rpc_spawn_slots_witness_deaf WSpawnSlotsDeaf WSpawnSlotsDeaf.cfg invariant PROPERTY Known)
tlc_test(tlc_rpc_spawn_slots_witness_lost WSpawnSlotsLost WSpawnSlotsLost.cfg invariant PROPERTY Known)
tlc_test(tlc_rpc_spawn_slots_witness_kept WSpawnSlotsKept WSpawnSlotsKept.cfg invariant PROPERTY DisownedNotHeld
         NIGHTLY)
tlc_test(tlc_rpc_spawn_slots_witness_twice WSpawnSlotsTwice WSpawnSlotsTwice.cfg invariant PROPERTY SaidOnce)
tlc_test(tlc_rpc_spawn_slots_witness_unseen WSpawnSlotsUnseen WSpawnSlotsUnseen.cfg invariant PROPERTY SaidOnSight)
foreach(seed 1 2 3 4)
    tlc_test(tlc_rpc_spawn_slots_trace_seed_${seed} SpawnSlotsTrace SpawnSlotsTrace.cfg pass PYWALK
             PYSCRIPT spawn_slots_walk.py DATA SpawnSlotsTraceData SEED ${seed} STEPS 150)
endforeach()
# The driver that says the stuck line at every failed spawn: its second telling on a host is a step the spec cannot
# take (a deadlock).
tlc_test(tlc_rpc_spawn_slots_trace_faulty_twice_rejected SpawnSlotsTrace SpawnSlotsTrace.cfg deadlock PYWALK
         PYSCRIPT spawn_slots_walk.py DATA SpawnSlotsTraceData SEED 1 STEPS 150 FAULTY twice)
foreach(fault deaf lost unseen)
    tlc_test(tlc_rpc_spawn_slots_trace_faulty_${fault}_rejected SpawnSlotsTrace SpawnSlotsTrace.cfg invariant
             PROPERTY TraceMatches PYWALK PYSCRIPT spawn_slots_walk.py DATA SpawnSlotsTraceData SEED 1 STEPS 150
             FAULTY ${fault})
endforeach()
tlc_test(tlc_rpc_spawn_slots_trace_faulty_kept_rejected SpawnSlotsTrace SpawnSlotsTrace.cfg invariant
         PROPERTY TraceMatches PYWALK PYSCRIPT spawn_slots_walk.py DATA SpawnSlotsTraceData SEED 1 STEPS 150
         FAULTY kept NIGHTLY)
# The wake (models/RpcWake.tla): sub-agents outliving the turn, the driver's wake, the server opening one turn per
# batch, a crossing wake dropped, a stop with no turn open, the idle host's grace. The spec per commit, its wider
# instance nightly, a reversed witness each for the driver before #214 (reapatend), the driver of #217, which dropped
# the result of an agent that ended inside the turn (runningonly), a server that opens a turn for every wake
# (intoturn), one that skips them (nevertaken), the driver before the busy line, which showed a kept host grey
# (grey), the server whose wake's turn with friend notes named the wake's results again (repeated), the driver that
# reaped its host at a turn the harness refused alone (refusalreaps) and the server whose recovery of that turn ended
# the driver keeping the host (recoverends), both before 2026-12-18; and the binding, the driver's own walk
# (drivers/rpc/wake_walk.py) over Codex's app server, with each fault shown rejected.
tlc_test(tlc_rpc_wake RpcWake RpcWake.cfg pass NIGHTLY)
tlc_test(tlc_rpc_wake_wide RpcWake RpcWakeWide.cfg pass WORKERS 4 NIGHTLY)
foreach(witness ReapAtEnd:invariant:ResultsKept RunningOnly:invariant:ResultsKept IntoTurn:invariant:OneTurn
                NeverTaken:liveness: Grey:invariant:GreyMeansStopped RefusalReaps:invariant:ResultsKept
                RecoverEnds:invariant:ResultsKept)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 expect)
    list(GET parts 2 property)
    string(TOLOWER "${fault}" lower)
    if(property)
        tlc_test(tlc_rpc_wake_witness_${lower} WWake${fault} WWake${fault}.cfg ${expect} PROPERTY ${property})
    else()
        tlc_test(tlc_rpc_wake_witness_${lower} WWake${fault} WWake${fault}.cfg ${expect})
    endif()
endforeach()
tlc_test(tlc_rpc_wake_witness_repeated WWakeRepeated WWakeRepeated.cfg invariant PROPERTY GivenOnce NIGHTLY)
foreach(seed 1 2 3 4)
    tlc_test(tlc_rpc_wake_trace_seed_${seed} RpcWakeTrace RpcWakeTrace.cfg pass PYWALK SEED ${seed} STEPS 600)
endforeach()
foreach(fault running-only reap no-busy refusal-reaps recover-ends)
    tlc_test(tlc_rpc_wake_trace_faulty_${fault}_rejected RpcWakeTrace RpcWakeTrace.cfg invariant PROPERTY TraceMatches
             PYWALK SEED 1 STEPS 600 FAULTY ${fault})
endforeach()
# Seed 5: seed 1 takes no wake with friend notes ready while the driver holds results.
tlc_test(tlc_rpc_wake_trace_faulty_repeat-notes_rejected RpcWakeTrace RpcWakeTrace.cfg invariant PROPERTY TraceMatches
         PYWALK SEED 5 STEPS 600 FAULTY repeat-notes NIGHTLY)
# nexus_ask_secret for every rpc harness (models/RpcAskSecret.tla, drivers/rpc/nexus_rpc/secret_tool.py Asker): one
# ask open, only in an open turn and only once the server said "secrets", numbers minted once, an answer resolving
# only its own ask, the open ask dropped at a turn's end. The spec per commit and a reversed witness each: a driver
# that asks without the feature (nofeature), one that resolves its open ask with any answer (anyanswer), one that
# keeps the open ask past its turn's end (keptatend).
tlc_test(tlc_rpc_ask_secret RpcAskSecret RpcAskSecret.cfg pass)
foreach(witness NoFeature:AskOnlyWithFeature AnyAnswer:AnswerOwnAsk KeptAtEnd:OpenInTurn)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 property)
    string(TOLOWER "${fault}" lower)
    tlc_test(tlc_rpc_ask_secret_witness_${lower} WAsk${fault} WAsk${fault}.cfg invariant PROPERTY ${property})
endforeach()
# The background work the Claude driver reports (models/ClaudeChildAgents.tla: Driver.children, busy): the spec per
# commit and a wider instance nightly, a workflow's agents per commit (75,874 states, 5 s), a reversed witness each
# for a driver that counts every task, one that ends a run on any run's notification, one that keeps its tasks across a new harness, the driver before busy (grey while a
# background shell runs or Claude has a result queued), one that counts shells but never says busy, one that ends
# without stopping its background commands and one that counts a workflow once whatever agents it runs; and the
# binding, the driver's own walk (test/agents-walk.ts), with each fault shown rejected.
tlc_test(tlc_claude_child_agents ClaudeChildAgents ClaudeChildAgents.cfg pass NIGHTLY)
tlc_test(tlc_claude_child_agents_wide ClaudeChildAgents ClaudeChildAgentsWide.cfg pass WORKERS 4 NIGHTLY)
tlc_test(tlc_claude_child_agents_workflow ClaudeChildAgents ClaudeChildAgentsWorkflow.cfg pass)
tlc_test(tlc_claude_child_agents_witness_all_tasks WClaudeAllTasks WClaudeAllTasks.cfg invariant PROPERTY DriverExact)
tlc_test(tlc_claude_child_agents_witness_any_run WClaudeAnyRun WClaudeAnyRun.cfg invariant PROPERTY DriverExact)
tlc_test(tlc_claude_child_agents_witness_no_clear WClaudeNoClear WClaudeNoClear.cfg invariant PROPERTY DriverExact)
tlc_test(tlc_claude_child_agents_witness_grey_main WClaudeGreyMain WClaudeGreyMain.cfg invariant PROPERTY GreyMeansStopped)
tlc_test(tlc_claude_child_agents_witness_no_busy WClaudeNoBusy WClaudeNoBusy.cfg invariant PROPERTY GreyMeansStopped)
tlc_test(tlc_claude_child_agents_witness_keep_commands WClaudeKeepCommands WClaudeKeepCommands.cfg invariant
         PROPERTY EndStopsCommands)
tlc_test(tlc_claude_child_agents_witness_flat_workflow WClaudeFlatWorkflow WClaudeFlatWorkflow.cfg invariant
         PROPERTY ShownExact)
foreach(seed 1 2 3)
    tlc_test(tlc_claude_child_agents_trace_seed_${seed} ClaudeChildAgentsTrace ClaudeChildAgentsTrace.cfg pass
             AGENTSWALK SEED ${seed} STEPS 600)
endforeach()
foreach(fault all-tasks any-run no-clear no-busy no-shells)
    tlc_test(tlc_claude_child_agents_trace_faulty_${fault}_rejected ClaudeChildAgentsTrace ClaudeChildAgentsTrace.cfg
             invariant PROPERTY TraceMatches AGENTSWALK SEED 1 STEPS 600 FAULTY ${fault})
endforeach()

# A harness's own name for the session, as the Claude driver reads it from Claude Code's transcript and the server keeps
# it (models/HarnessName.tla; drivers/claude/src/session-title.ts): the spec per commit (two names, two title lines a
# session, two sessions, a restart: 19,880 states, 2 s) and nightly with three title lines (401,564 states, 15 s on two
# workers); a reversed witness per property, each a planted bug TLC must reject; and the reader's walk
# (drivers/claude/test/title-walk.ts), each seed's trace a behaviour of the spec, with each fault planted in the walk's
# reader rejected (TraceMatches).
tlc_test(tlc_harness_name HarnessName HarnessName.cfg pass)
tlc_test(tlc_harness_name_wide HarnessName HarnessNameWide.cfg pass NIGHTLY)
foreach(witness AiWins:invariant:Follows Partial:invariant:WholeLines Keep:invariant:HeldIsRead
                Repeat:action:OnlyChanges)
    string(REPLACE ":" ";" parts "${witness}")
    list(GET parts 0 fault)
    list(GET parts 1 expect)
    list(GET parts 2 property)
    string(TOLOWER "${fault}" lower)
    tlc_test(tlc_harness_name_witness_${lower} WHarnessName${fault} witnesses/WHarnessName${fault}.cfg ${expect}
             PROPERTY ${property})
endforeach()
foreach(seed 1 2 3 4)
    tlc_test(tlc_claude_title_trace_seed_${seed} HarnessNameTrace HarnessNameTrace.cfg pass
             NODEWALK title-walk.js DATA HarnessNameTraceData SEED ${seed} STEPS 400)
endforeach()
foreach(fault ai-wins partial keep repeat)
    tlc_test(tlc_claude_title_trace_faulty_${fault}_rejected HarnessNameTrace HarnessNameTrace.cfg invariant
             PROPERTY TraceMatches NODEWALK title-walk.js DATA HarnessNameTraceData SEED 1 STEPS 400 FAULTY ${fault})
endforeach()

# The unit test runs under the sanitizers with the model's programs (cmake --build <dir> --target model_checks).
add_dependencies(model_checks driver_protocol_test)

foreach(group roundtrip encode_refusals property chunking refusals strings numbers forward secrets house limit steering
              steering_driver compaction session_name mail)
    add_test(NAME driver_unit_${group} COMMAND driver_protocol_test ${group})
    set_tests_properties(driver_unit_${group} PROPERTIES LABELS unit TIMEOUT 60)
endforeach()

# The functional test starts the fake driver through Prax's lib/process: with the window's logic (NEXUS_WINDOW_LOGIC in
# CMakeLists.txt), where lib/process links, and with the fake driver (not on Windows).
if(NEXUS_WINDOW_LOGIC AND NOT WIN32)
    add_executable(driver_fake_test fake_driver_test.cpp)
    target_link_libraries(driver_fake_test PRIVATE nexus_driver prax::process)
    target_compile_options(driver_fake_test PRIVATE ${warnings})
    add_dependencies(driver_fake_test nexus_fake_driver)

    set(functional_dir "${CMAKE_CURRENT_BINARY_DIR}/functional")
    file(MAKE_DIRECTORY "${functional_dir}")
    # One entry per case, so they run in parallel; each case uses files of its own names.
    foreach(case exchange refused raw no_block ignore_sigterm order send_while_open hang options starts ignore_eof stream
            prompts mock)
        add_test(NAME driver_fake_${case} COMMAND driver_fake_test $<TARGET_FILE:nexus_fake_driver> ${case}
            WORKING_DIRECTORY "${functional_dir}")
        set_tests_properties(driver_fake_${case} PROPERTIES LABELS functional TIMEOUT 60)
    endforeach()
endif()

# Each Go module's unit tests are compiled as part of the build (`go test -run '^$'` compiles, links and vets them and
# runs none), so that ctest only runs them. Compiled in ctest instead, seven modules at once under `ctest -j`, each
# `go test` using every core, they took 52 to 73 s of their 120 s on an 8-core WSL1 machine with a cold cache, and timed
# out on a smaller one; compiled here, 2 to 8 s. The environment matches the tests' (GOTOOLCHAIN=local, CGO as is), so
# they find what this compiled in the build cache.
function(nexus_go_tests_compiled name dir)
    file(GLOB_RECURSE inputs CONFIGURE_DEPENDS ${dir}/*.go ${dir}/go.mod ${dir}/go.sum)
    file(GLOB capabilities CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tools/capabilities/*.go)
    set(stamp ${CMAKE_CURRENT_BINARY_DIR}/go_tests_${name}.stamp)
    add_custom_command(OUTPUT ${stamp}
        COMMAND ${CMAKE_COMMAND} -E env GOTOOLCHAIN=local ${NEXUS_GO} test -count=1 -run ^$ ./...
        COMMAND ${CMAKE_COMMAND} -E touch ${stamp}
        WORKING_DIRECTORY ${dir}
        DEPENDS ${inputs} ${capabilities}
        VERBATIM)
    add_custom_target(nexus_go_tests_${name} ALL DEPENDS ${stamp})
endfunction()

if(TARGET nexus_roadmap_tool)
    nexus_go_tests_compiled(roadmap ${PROJECT_SOURCE_DIR}/tools/roadmap)
    add_test(NAME driver_roadmap COMMAND ${NEXUS_GO} test ./...)
    set_tests_properties(driver_roadmap PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tools/roadmap
        LABELS unit TIMEOUT 120 ENVIRONMENT "GOTOOLCHAIN=local")
endif()

if(TARGET nexus_cairn_tool)
    nexus_go_tests_compiled(cairn ${PROJECT_SOURCE_DIR}/tools/cairn)
    add_test(NAME driver_cairn COMMAND ${NEXUS_GO} test ./...)
    set_tests_properties(driver_cairn PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tools/cairn
        LABELS unit TIMEOUT 120 ENVIRONMENT "GOTOOLCHAIN=local")
endif()

if(TARGET nexus_reserve_tool)
    nexus_go_tests_compiled(reserve ${PROJECT_SOURCE_DIR}/tools/reserve)
    add_test(NAME driver_reserve COMMAND ${NEXUS_GO} test ./...)
    set_tests_properties(driver_reserve PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tools/reserve
        LABELS unit TIMEOUT 120 ENVIRONMENT "GOTOOLCHAIN=local")
endif()

if(TARGET nexus_sprint_tool)
    nexus_go_tests_compiled(sprint ${PROJECT_SOURCE_DIR}/tools/sprint)
    add_test(NAME driver_sprint COMMAND ${NEXUS_GO} test -count=1 ./...)
    set_tests_properties(driver_sprint PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tools/sprint
        LABELS unit TIMEOUT 120 ENVIRONMENT "GOTOOLCHAIN=local")
endif()

if(TARGET nexus_tools_tool)
    add_test(NAME driver_config_package COMMAND python3 ${PROJECT_SOURCE_DIR}/tests/driver/config_package.py ${CMAKE_BINARY_DIR}/nexus-config)
    set_tests_properties(driver_config_package PROPERTIES LABELS functional TIMEOUT 120)
    add_test(NAME driver_vault_package COMMAND python3 ${PROJECT_SOURCE_DIR}/tests/driver/vault_package.py ${CMAKE_BINARY_DIR})
    set_tests_properties(driver_vault_package PROPERTIES LABELS functional TIMEOUT 120)
    foreach(helper IN ITEMS toolkit sandbox secrets)
        nexus_go_tests_compiled(${helper} ${PROJECT_SOURCE_DIR}/tools/${helper})
        add_test(NAME driver_${helper} COMMAND ${NEXUS_GO} test ./...)
        set_tests_properties(driver_${helper} PROPERTIES WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}/tools/${helper}
            LABELS unit TIMEOUT 120 ENVIRONMENT "GOTOOLCHAIN=local")
    endforeach()
    add_test(NAME driver_port_matrix COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/toolkit/check_ports.py)
    set_tests_properties(driver_port_matrix PROPERTIES LABELS unit TIMEOUT 30)
endif()

# The agents soak's driver (soak_driver.cpp): the protocol on its own clock, sub-agents that outlive their turn and wake
# the AI, crashes and usage limits, and the truth it acts out written for tests/link/agents_soak.cpp to check against.
if(NOT WIN32)
    add_executable(nexus_soak_driver soak_driver.cpp)
    target_link_libraries(nexus_soak_driver PRIVATE nexus_driver)
    target_compile_options(nexus_soak_driver PRIVATE ${warnings})
    set_target_properties(nexus_soak_driver PROPERTIES OUTPUT_NAME nexus-soak-driver)
endif()
