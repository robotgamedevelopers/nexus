# Tests of the server's durable state (src/store/), with four labels:
#   unit           store_test: the journal, the store and MemFs, in memory, crashes injected at every write and sync;
#                  no time, no sockets, no files (one ctest entry per group, so they run in parallel); durable_test:
#                  nexus-server's Hub over the store the same way (a restart, a reconnecting window's resent actions,
#                  a crash at every write and sync)
#   functional     store_functional_test: the store on the real filesystem in its own working directory, a process
#                  killed while it commits and the store reopened
#   model          TLC: models/store/Journal.tla on two instances, every reversed witness rejected, code traces
#                  (journal_walk) checked against the spec over several seeds, and faulty journals' traces rejected.
#                  Needs TLA2TOOLS_JAR and java.
#   model_nightly  TLC: the largest instance (the nightly workflow)

set(warnings ${NEXUS_WARNINGS})

add_executable(store_test store_test.cpp)
target_link_libraries(store_test PRIVATE nexus_store)
target_compile_options(store_test PRIVATE ${warnings})

add_executable(durable_test durable_test.cpp)
target_link_libraries(durable_test PRIVATE nexus_durable)
target_compile_options(durable_test PRIVATE ${warnings})

# The trace walk of a session's life, made and closed, over the Hub and the DurableStore (models/SessionLife.tla).
add_executable(session_close_walk session_close_walk.cpp)
target_link_libraries(session_close_walk PRIVATE nexus_durable)
target_compile_options(session_close_walk PRIVATE ${warnings})

add_executable(journal_walk journal_walk.cpp)
target_link_libraries(journal_walk PRIVATE nexus_store)
target_compile_options(journal_walk PRIVATE ${warnings})

# The store's lock and the server's start-up order (src/server/start_order.h) for several processes on one MemFs.
add_executable(store_lock_walk store_lock_walk.cpp)
target_link_libraries(store_lock_walk PRIVATE nexus_store)
target_compile_options(store_lock_walk PRIVATE ${warnings})

# The store on the real filesystem: POSIX, like nexus-server (not built natively on Windows, where nexus-server runs inside WSL2: CMakeLists.txt NEXUS_LINK).
if(NOT WIN32)
    add_executable(store_functional_test store_functional_test.cpp)
    target_link_libraries(store_functional_test PRIVATE nexus_store)
    target_compile_options(store_functional_test PRIVATE ${warnings})
endif()

# The programs the unit and model tests run, built with the model's (cmake --build <dir> --target model_checks), so
# the sanitizer and model jobs build them without the app.
add_custom_target(store_checks DEPENDS store_test durable_test journal_walk store_lock_walk session_close_walk)
add_dependencies(model_checks store_checks)

foreach(group codec memfs journal journal_crash store ids at_max store_crash driver migrate dequeue formats entry_time instance closed names archived clean ended_work lock
              start_order turn_mail)
    add_test(NAME store_unit_${group} COMMAND store_test ${group})
    set_tests_properties(store_unit_${group} PROPERTIES LABELS unit TIMEOUT 60)
endforeach()
foreach(group restart resend crash batch batch_flush take migrate kinds switch_notice_reconnect answer_reconnect peer_reconnect compaction_reconnect entry_time bus_reconnect
              bus_history native_bus bus_sent_time native_bus_held ledger ledger_text ledger_backlog return_brief
              native_bus_outside native_bus_outside_session friend_status friend_notes friend_notes_hub native_bus_envelope close archive_writes_nothing clean close_batch load
              several_sessions)
    add_test(NAME durable_unit_${group} COMMAND durable_test ${group})
    set_tests_properties(durable_unit_${group} PROPERTIES LABELS unit TIMEOUT 60)
endforeach()

if(NOT WIN32)
    set(functional_dir "${CMAKE_CURRENT_BINARY_DIR}/functional")
    file(MAKE_DIRECTORY "${functional_dir}")
    add_test(NAME store_functional COMMAND store_functional_test WORKING_DIRECTORY "${functional_dir}")
    set_tests_properties(store_functional PROPERTIES LABELS functional TIMEOUT 60)
    # The swap's store lock taken back from a descriptor handed across an exec (Fs::adopt_lock): on every pull request
    # (tests/tiers.txt).
    add_test(NAME store_functional_adopt_lock COMMAND store_functional_test adopt_lock WORKING_DIRECTORY "${functional_dir}")
    set_tests_properties(store_functional_adopt_lock PROPERTIES LABELS functional TIMEOUT 60)
    # A listing cut short by readdir's error is refused (Fs::list), the error made by the preloaded shim
    # (tests/fs_fault_shim.c): Linux only.
    if(TARGET nexus_fs_fault_shim)
        add_dependencies(store_functional_test nexus_fs_fault_shim)
        add_test(NAME store_functional_readdir_fails COMMAND store_functional_test readdir_fails
                 WORKING_DIRECTORY "${functional_dir}")
        set_tests_properties(store_functional_readdir_fails PROPERTIES LABELS functional TIMEOUT 60
            ENVIRONMENT "LD_PRELOAD=$<TARGET_FILE:nexus_fs_fault_shim>")
    endif()
endif()

set(store_models "${PROJECT_SOURCE_DIR}/models/store")
set(store_tlc "${CMAKE_CURRENT_SOURCE_DIR}/tlc.cmake")

# store_tlc_test(<name> <module> <cfg> <expect> [PROPERTY p] [WALK args...] [WORKERS w] [NIGHTLY])
function(store_tlc_test name module cfg expect)
    cmake_parse_arguments(T "NIGHTLY" "PROPERTY;WORKERS;WALKER;MODELSDIR" "WALK" ${ARGN})
    # WORKERS unless given: 1 for a reversed witness or a walk's trace check (tests/model/CMakeLists.txt, tlc_test,
    # says why), 4 for a spec instance.
    if(NOT T_WORKERS)
        if(NOT expect STREQUAL "pass" OR T_WALK)
            set(T_WORKERS 1)
        else()
            set(T_WORKERS 4)
        endif()
    endif()
    set(label model)
    set(cap 60)
    if(T_NIGHTLY)
        set(label model_nightly)
        set(cap 300)
    endif()
    nexus_tlc_limits(${cap} cap ctest_timeout)
    set(models ${store_models})
    if(T_MODELSDIR)
        set(models ${T_MODELSDIR})
    endif()
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/tlc/${name} -DMODELS=${models} -DMODULE=${module} -DCFG=${cfg}
             -DEXPECT=${expect} -DWORKERS=${T_WORKERS} -DCAP=${cap})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    if(T_WALK)
        string(REPLACE ";" "," walk_args "${T_WALK}")
        if(T_WALKER STREQUAL "store_lock_walk")
            list(APPEND defs -DWALK=$<TARGET_FILE:store_lock_walk> -DWALK_ARGS=${walk_args}
                 -DWALK_OUT=StoreLockTraceData.tla)
        elseif(T_WALKER STREQUAL "session_close_walk")
            list(APPEND defs -DWALK=$<TARGET_FILE:session_close_walk> -DWALK_ARGS=${walk_args}
                 -DWALK_OUT=SessionLifeTraceData.tla)
        else()
            list(APPEND defs -DWALK=$<TARGET_FILE:journal_walk> -DWALK_ARGS=${walk_args})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${store_tlc})
    nexus_tlc_processors(${T_WORKERS} processors)
    set_tests_properties(${name} PROPERTIES LABELS ${label} ${ctest_timeout} PROCESSORS ${processors})
endfunction()

# The spec, every invariant, no error: four writes (310k states), and records of two lengths. Eight TLC workers on the
# spec (16 s on a loaded tlc runner host), four on the lengths (ctest counts each worker as one of its slots), eight on
# the nightly instance.
store_tlc_test(tlc_journal_spec   Journal Journal.cfg     pass WORKERS 8)
store_tlc_test(tlc_journal_lens   Journal JournalLens.cfg pass NIGHTLY)
store_tlc_test(tlc_journal_rot    Journal JournalRot.cfg  pass NIGHTLY)
store_tlc_test(tlc_journal_large  Journal JournalLarge.cfg pass WORKERS 8 NIGHTLY)
# Record numbers at their highest (MaxSeq 2): append and compaction refused there, a snapshot of it refused at open.
store_tlc_test(tlc_journal_max    Journal JournalMax.cfg  pass)

# Reversed witnesses: each broken variant must be rejected by the invariant named.
store_tlc_test(tlc_journal_witness_accept_torn    Journal witnesses/JAcceptTorn.cfg       invariant PROPERTY NoTornAccepted)
store_tlc_test(tlc_journal_witness_cut_too_far    Journal witnesses/JCutTooFar.cfg        invariant PROPERTY NoAckedLost)
store_tlc_test(tlc_journal_witness_no_truncate    Journal witnesses/JNoTruncate.cfg       invariant PROPERTY NoAckedLost)
store_tlc_test(tlc_journal_witness_ack_before_sync Journal witnesses/JAckBeforeSync.cfg   invariant PROPERTY NoAckedLost)
store_tlc_test(tlc_journal_witness_rename_before_sync Journal witnesses/JRenameBeforeSync.cfg invariant
               PROPERTY NotBroken)
store_tlc_test(tlc_journal_witness_no_dir_sync    Journal witnesses/JNoDirSync.cfg        invariant PROPERTY NoAckedLost)
store_tlc_test(tlc_journal_witness_compact_no_sync Journal witnesses/JCompactNoSync.cfg   invariant PROPERTY NotBroken)
store_tlc_test(tlc_journal_witness_no_skip        Journal witnesses/JNoSkip.cfg           invariant
               PROPERTY RecoveredWritten)
store_tlc_test(tlc_journal_witness_trunc_off_by_one Journal witnesses/JTruncOffByOne.cfg  invariant PROPERTY CutExact)
store_tlc_test(tlc_journal_witness_snap_too_long  Journal witnesses/JSnapTooLong.cfg      invariant PROPERTY NotBroken)
store_tlc_test(tlc_journal_witness_no_open_sync   Journal witnesses/JNoOpenSync.cfg       invariant PROPERTY NoAckedLost)
store_tlc_test(tlc_journal_witness_no_fail_cut    Journal witnesses/JNoFailCut.cfg        invariant PROPERTY NoAckedLost)
store_tlc_test(tlc_journal_witness_no_aside       Journal witnesses/JNoAside.cfg          invariant
               PROPERTY NoWholeRecordDestroyed)
# What no code guards: the cut after a failed flush fails too, and a process started before the machine restarts builds
# on the never-durable batch. The journal says so; the model shows the loss.
store_tlc_test(tlc_journal_witness_cut_fails      Journal witnesses/JCutFails.cfg         invariant PROPERTY NoAckedLost)
store_tlc_test(tlc_journal_witness_refuse_covered Journal witnesses/JRefuseCovered.cfg    invariant
               PROPERTY RefusesOnlyWithCause)
# Record numbers that wrap past the highest (main before the bound: record 0 after 2^64 - 1), and a compaction at the
# highest number, which the code refuses.
store_tlc_test(tlc_journal_witness_wrap_seq       Journal witnesses/JWrapSeq.cfg          invariant PROPERTY NoWrap)
store_tlc_test(tlc_journal_witness_wrap_seq_order Journal witnesses/JWrapSeqOrder.cfg     action
               PROPERTY SeqNeverDecreases)
store_tlc_test(tlc_journal_witness_compact_at_max Journal witnesses/JCompactAtMax.cfg     invariant PROPERTY NoWrap)

# Trace binding: the real journal's random walks on MemFs, each a behaviour of Journal.tla.
foreach(seed 1 2 3 4 5)
    store_tlc_test(tlc_journal_trace_seed_${seed} JournalTrace JournalTrace.cfg pass WALK ${seed} 1000)
endforeach()
# The same with the highest record number lowered (--max-seq; the trace binds MaxSeq to it), so each walk reaches it:
# every append and compaction there refused (the step refuse, the spec's RefuseAtMax), and the journal opened at it.
foreach(seed 1 2 3)
    store_tlc_test(tlc_journal_trace_max_seq_seed_${seed} JournalTrace JournalTrace.cfg pass
                   WALK ${seed} 1000 --max-seq 200)
endforeach()
# The same with damage to the log's durable bytes (--rot), checked without the two properties damage may break.
# Seeds whose walk opens from the snapshot at least once (Recovery::from_snapshot).
foreach(seed 2 4 5 7 10)
    store_tlc_test(tlc_journal_trace_rot_seed_${seed} JournalTrace JournalTraceRot.cfg pass
                   WALK ${seed} 1000 --rot)
endforeach()

# The same with the cut after each failed flush failing too (--cut-fails); the machine then crashes before the next open.
foreach(seed 1 2 3)
    store_tlc_test(tlc_journal_trace_cut_fails_seed_${seed} JournalTrace JournalTrace.cfg pass
                   WALK ${seed} 1000 --cut-fails)
endforeach()

# The binding can fail: a faulty journal's trace must be rejected. A recovery that keeps a torn record or cuts too far
# decides differently from the spec (TraceMatches); one that leaves the torn tail, or a sync that does not sync, takes
# a step the spec cannot (deadlock), as does one that trusts the log at open without syncing it, or one that leaves a
# batch whose flush failed in the log, or one that cuts whole records past a damaged one without keeping them aside.
store_tlc_test(tlc_journal_trace_accept_torn_rejected JournalTrace JournalTrace.cfg invariant PROPERTY TraceMatches
               WALK 1 1000 --fault accept-torn)
store_tlc_test(tlc_journal_trace_cut_too_far_rejected JournalTrace JournalTrace.cfg invariant PROPERTY TraceMatches
               WALK 1 1000 --fault cut-too-far)
store_tlc_test(tlc_journal_trace_no_truncate_rejected JournalTrace JournalTrace.cfg deadlock
               WALK 1 1000 --fault no-truncate)
store_tlc_test(tlc_journal_trace_no_sync_rejected     JournalTrace JournalTrace.cfg deadlock
               WALK 1 1000 --fault no-sync)
store_tlc_test(tlc_journal_trace_no_open_sync_rejected JournalTrace JournalTrace.cfg deadlock
               WALK 1 1000 --fault no-open-sync)
store_tlc_test(tlc_journal_trace_no_fail_cut_rejected JournalTrace JournalTrace.cfg deadlock
               WALK 1 1000 --fault no-fail-cut)
store_tlc_test(tlc_journal_trace_no_keep_aside_rejected JournalTrace JournalTrace.cfg deadlock
               WALK 1 1000 --fault no-keep-aside)
store_tlc_test(tlc_journal_trace_refuse_covered_rejected JournalTrace JournalTraceRot.cfg invariant
               PROPERTY TraceMatches WALK 5 1000 --rot --fault refuse-covered)

# The store's lock and the start (models/store/StoreLock.tla): two servers and a reader with Serves under fairness,
# two servers and a directory moved aside, three servers, two servers with failed steps (Serves and RefusedServes), and
# readers with no bound on reads (the gate: NoNewReaderWhileWriterWaits); every safety property.
store_tlc_test(tlc_store_lock_spec  StoreLock StoreLock.cfg      pass NIGHTLY)
store_tlc_test(tlc_store_lock_move  StoreLock StoreLockMove.cfg  pass NIGHTLY)
store_tlc_test(tlc_store_lock_three StoreLock StoreLockThree.cfg pass WORKERS 8 NIGHTLY)
# Nightly: the three servers with four records, the per-commit instance before it was cut to three for CI's cap.
store_tlc_test(tlc_store_lock_four  StoreLock StoreLockFour.cfg  pass WORKERS 8 NIGHTLY)
store_tlc_test(tlc_store_lock_fail  StoreLock StoreLockFail.cfg  pass NIGHTLY)
store_tlc_test(tlc_store_lock_gate  StoreLock StoreLockGate.cfg  pass)
# Reversed witnesses: the order before the lock (two writers, a record written unlocked, a number written twice, the
# queued prompt sent twice); the drivers restored before the socket; writes by the store's name after it moved; a stop
# that removes the socket file its name names; a held lock taken as another server, and readers taken as one (Serves);
# a connection taken as a server serving (RefusedServes); and no gate (NoNewReaderWhileWriterWaits).
store_tlc_test(tlc_store_lock_witness_two_writers StoreLock witnesses/LUnlockedTwoWriters.cfg invariant
               PROPERTY OneWriter)
store_tlc_test(tlc_store_lock_witness_unlocked_writes StoreLock witnesses/LUnlockedWrites.cfg invariant
               PROPERTY LockedWrites)
store_tlc_test(tlc_store_lock_witness_seqs StoreLock witnesses/LUnlockedSeqs.cfg invariant PROPERTY SeqsUnique)
store_tlc_test(tlc_store_lock_witness_sent_twice StoreLock witnesses/LUnlockedSentTwice.cfg invariant
               PROPERTY SentOnce)
store_tlc_test(tlc_store_lock_witness_restore_first StoreLock witnesses/LRestoreFirst.cfg invariant
               PROPERTY ListenedWrites)
store_tlc_test(tlc_store_lock_witness_by_path StoreLock witnesses/LByPath.cfg invariant PROPERTY LockedWrites)
store_tlc_test(tlc_store_lock_witness_unlink_by_path StoreLock witnesses/LUnlinkByPath.cfg invariant
               PROPERTY SocketKept)
store_tlc_test(tlc_store_lock_witness_held_refused StoreLock witnesses/LHeldRefused.cfg temporal PROPERTY Serves)
store_tlc_test(tlc_store_lock_witness_reader_refused StoreLock witnesses/LReaderRefused.cfg temporal PROPERTY Serves)
store_tlc_test(tlc_store_lock_witness_connect_probe StoreLock witnesses/LConnectProbe.cfg temporal
               PROPERTY RefusedServes)
store_tlc_test(tlc_store_lock_witness_no_gate StoreLock witnesses/LNoGate.cfg action
               PROPERTY NoNewReaderWhileWriterWaits)
# Trace binding (functional: real files and the system's locks, in the test's own directory): the real StartOrder
# through take_step, Store::open's lock through PosixFs, and a reader's shared lock; each walk a behaviour of
# StoreLock.tla. The binding can fail: the order before the lock (an open with no lock), the drivers restored before the
# socket, a held lock refused at once, readers taken for a writer, and a reader let in while a writer waits (no gate)
# each take a step the spec cannot (deadlock).
foreach(seed 1 2 3 4 5)
    store_tlc_test(tlc_store_lock_trace_seed_${seed} StoreLockTrace StoreLockTrace.cfg pass
                   WALKER store_lock_walk WALK ${seed} 2000)
endforeach()
foreach(fault unlocked restore-first held-refused reader-busy no-gate)
    store_tlc_test(tlc_store_lock_trace_${fault}_rejected StoreLockTrace StoreLockTrace.cfg deadlock
                   WALKER store_lock_walk WALK 1 2000 --faulty-${fault})
endforeach()

# A session's life over the store (models/SessionLife.tla): made, worked in, its turns, closed for good or archived
# (asked or not), loaded, flushed and crashed. The spec on two places and four ids, every invariant, ClosedStays and
# CleanLoad (three places and four ids nightly); its reversed witnesses (a close still counted, a close told but never
# made durable, a restart that mints from the count, a load of a session closed for good, one past the limit, one under
# a new id, one that keeps the cut turn, one told but never made durable, a dirty session archived unasked); the code's
# walks on four seeds checked step by step against it (session_close_walk: the Hub over a DurableStore on MemFs); and
# the walks of the broken code rejected.
set(session_models "${PROJECT_SOURCE_DIR}/models")
store_tlc_test(tlc_session_life_spec SessionLife SessionLife.cfg pass WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_wide SessionLife SessionLifeWide.cfg pass WORKERS 2 NIGHTLY MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_counts_closed_rejected SessionLife witnesses/WSessionCountsClosed.cfg invariant
               PROPERTY CountIsOpen WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_volatile_close_rejected SessionLife witnesses/WSessionVolatileClose.cfg invariant
               PROPERTY CloseDurable WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_id_reuse_rejected SessionLife witnesses/WSessionIdReuse.cfg invariant
               PROPERTY IdsNeverReused WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_load_final_rejected SessionLife witnesses/WSessionLoadFinal.cfg action
               PROPERTY ClosedStays WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_load_limit_rejected SessionLife witnesses/WSessionLoadLimit.cfg invariant
               PROPERTY CountIsOpen WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_load_renumber_rejected SessionLife witnesses/WSessionLoadRenumber.cfg invariant
               PROPERTY LoadKeepsId WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_load_stale_rejected SessionLife witnesses/WSessionLoadStale.cfg action
               PROPERTY CleanLoad WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_load_volatile_rejected SessionLife witnesses/WSessionLoadVolatile.cfg invariant
               PROPERTY LoadDurable WORKERS 2 MODELSDIR ${session_models})
store_tlc_test(tlc_session_life_dirty_unasked_rejected SessionLife witnesses/WSessionDirtyUnasked.cfg invariant
               PROPERTY DirtyNeverArchivedUnasked WORKERS 2 MODELSDIR ${session_models})
foreach(seed 1 2 3 4)
    store_tlc_test(tlc_session_life_trace_seed_${seed} SessionLifeTrace SessionLifeTrace.cfg pass WORKERS 1
                   MODELSDIR ${session_models} WALKER session_close_walk WALK ${seed} 300)
endforeach()
foreach(fault count volatile vload stale dirty)
    store_tlc_test(tlc_session_life_trace_${fault}_rejected SessionLifeTrace SessionLifeTrace.cfg invariant
                   PROPERTY Matches WORKERS 1 MODELSDIR ${session_models} WALKER session_close_walk
                   WALK 1 300 --fault ${fault})
endforeach()

# The journal fuzz target's checks and seeds (journal_fuzz_check.h), in every build: journal_fuzz_seeds writes the seed
# corpus from a real store's records, and journal_fuzz_selftest (a unit test) runs the checks over the seeds with the
# journal as it is, where they must pass, and with each of Journal::open's parsing faults, each of which they must
# catch.
add_library(nexus_journal_fuzz_checks STATIC journal_fuzz_check.cpp journal_fuzz_corpus.cpp)
target_link_libraries(nexus_journal_fuzz_checks PUBLIC nexus_store)
target_compile_options(nexus_journal_fuzz_checks PRIVATE ${warnings})

add_executable(journal_fuzz_seeds journal_fuzz_seeds.cpp)
target_link_libraries(journal_fuzz_seeds PRIVATE nexus_journal_fuzz_checks)
target_compile_options(journal_fuzz_seeds PRIVATE ${warnings})

add_executable(journal_fuzz_selftest journal_fuzz_selftest.cpp)
target_link_libraries(journal_fuzz_selftest PRIVATE nexus_journal_fuzz_checks)
target_compile_options(journal_fuzz_selftest PRIVATE ${warnings})
add_test(NAME store_unit_fuzz_checks COMMAND journal_fuzz_selftest)
set_tests_properties(store_unit_fuzz_checks PROPERTIES LABELS unit TIMEOUT 60)

# The journal's fuzz target (NEXUS_FUZZ, CMakeLists.txt; docs/ci-tiers.md, "Sanitizers and fuzzing"): the log and
# snapshot a crash or a damaged disk could leave, through Journal::open and Store::open on a MemFs, under
# AddressSanitizer and UndefinedBehaviorSanitizer. libFuzzer is led by coverage, so the code it reads is built again
# here with SanitizerCoverage (-fsanitize=fuzzer-no-link): nexus_store's own sources (taken from that target, never
# listed twice) and the checks, in nexus_store_fuzz, which only journal_fuzz links. No ctest entry: a fuzz run is the
# CI's (.github/journal-fuzz.sh: ci.yml's journal-fuzz briefly, the nightly's journal-fuzz for long).
if(NEXUS_FUZZ)
    get_target_property(store_sources nexus_store SOURCES)
    get_target_property(store_source_dir nexus_store SOURCE_DIR)
    list(TRANSFORM store_sources PREPEND "${store_source_dir}/")
    add_library(nexus_store_fuzz STATIC ${store_sources} journal_fuzz_check.cpp journal_fuzz_corpus.cpp)
    get_target_property(store_includes nexus_store INCLUDE_DIRECTORIES)
    target_include_directories(nexus_store_fuzz PUBLIC ${store_includes})
    target_compile_options(nexus_store_fuzz PRIVATE ${warnings} -fsanitize=fuzzer-no-link,address,undefined
        -fno-sanitize-recover=all)

    add_executable(journal_fuzz journal_fuzz.cpp)
    target_link_libraries(journal_fuzz PRIVATE nexus_store_fuzz)
    target_compile_options(journal_fuzz PRIVATE ${warnings} -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
    target_link_options(journal_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
endif()
