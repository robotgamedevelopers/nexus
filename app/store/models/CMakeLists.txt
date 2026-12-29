if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_STORE_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_store_java java)
if(NOT app_store_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "APP_STORE_MODELS is ON but java is not on PATH")
endif()

function(app_store_tlc name module cfg expect)
    cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}
             -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
    if(T_PROPERTY)
        list(APPEND defs -DPROPERTY=${T_PROPERTY})
    endif()
    if(T_NODEADLOCK)
        list(APPEND defs -DNODEADLOCK=ON)
    endif()
    if(T_WALK)
        list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
        if(T_FAULTY)
            list(APPEND defs -DFAULTY=${T_FAULTY})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    if(APP_STORE_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

app_store_tlc(app_store_tlc_model AppStore AppStore.cfg pass)
app_store_tlc(app_store_tlc_partial_tx AppStore witnesses/WAppStorePartialTx.cfg invariant PROPERTY TxAtomic)
app_store_tlc(app_store_tlc_watch_before AppStore witnesses/WAppStoreWatchBeforeSync.cfg invariant PROPERTY WatchDurable)
app_store_tlc(app_store_tlc_compact_loss AppStore witnesses/WAppStoreCompactLoss.cfg invariant PROPERTY NoAckedLost)
app_store_tlc(app_store_tlc_break_major AppStore witnesses/WAppStoreBreakMajor.cfg invariant PROPERTY SchemaSafe)
app_store_tlc(app_store_tlc_no_lock AppStore witnesses/WAppStoreNoLock.cfg invariant PROPERTY LockMutex)
app_store_tlc(app_store_tlc_ignore_mid AppStore witnesses/WAppStoreIgnoreMidCorrupt.cfg invariant PROPERTY MidCorruptRefused)
app_store_tlc(app_store_tlc_aside StoreAside StoreAside.cfg pass NODEADLOCK)
app_store_tlc(app_store_tlc_aside_notelast StoreAside witnesses/WStoreAsideNoteLast.cfg invariant PROPERTY NeverSilent NODEADLOCK)
app_store_tlc(app_store_tlc_aside_noteheld StoreAside witnesses/WStoreAsideNoteHeld.cfg invariant PROPERTY NeverSilent NODEADLOCK)
app_store_tlc(app_store_tlc_aside_nofloor StoreAside witnesses/WStoreAsideNoFloor.cfg invariant PROPERTY NeverSilent NODEADLOCK)
app_store_tlc(app_store_tlc_aside_toldfirst StoreAside witnesses/WStoreAsideToldFirst.cfg invariant PROPERTY NeverSilent NODEADLOCK)
app_store_tlc(app_store_tlc_aside_sameseq StoreAside witnesses/WStoreAsideSameSeq.cfg invariant PROPERTY NoNumberTwice NODEADLOCK)
app_store_tlc(app_store_tlc_aside_goeson StoreAside witnesses/WStoreAsideGoesOn.cfg invariant PROPERTY NoGap NODEADLOCK)
app_store_tlc(app_store_tlc_aside_noaside StoreAside witnesses/WStoreAsideNoAside.cfg invariant PROPERTY KeptWhole NODEADLOCK)
app_store_tlc(app_store_tlc_aside_empties StoreAside witnesses/WStoreAsideEmpties.cfg invariant PROPERTY NotEmptied NODEADLOCK)
app_store_tlc(app_store_tlc_aside_refuse StoreAside witnesses/WStoreAsideRefuse.cfg temporal PROPERTY Settles NODEADLOCK)
# The real store's steps, each read back from the disk: damage of every kind, and the power cut at every step of the open.
foreach(seed 1 2 3 4 5 6)
    app_store_tlc(app_store_tlc_aside_trace_${seed} StoreAsideTrace StoreAsideTrace.cfg pass
                  WALK app_store_aside_walk DATA StoreAsideTraceData SEED ${seed} STEPS 150)
endforeach()
# A walk that hides a note is refused at that record.
app_store_tlc(app_store_tlc_aside_trace_faulty StoreAsideTrace StoreAsideTrace.cfg deadlock
              WALK app_store_aside_walk DATA StoreAsideTraceData SEED 1 STEPS 80 FAULTY note)
# Row 3.8 (ENG-4): an uncertain commit answered as a definite Failed; a resend would write it twice.
app_store_tlc(app_store_tlc_uncertain_as_failed AppStore witnesses/WAppStoreUncertainAsFailed.cfg invariant PROPERTY FailedMeansAbsent)
# Row 3.8 (ENG-4): an engine that keeps answering after its store failed, instead of failing stop.
app_store_tlc(app_store_tlc_serve_failed AppStore witnesses/WAppStoreServeFailed.cfg invariant PROPERTY NoStaleAnswer)

foreach(seed 1 2 3)
    app_store_tlc(app_store_tlc_trace_${seed} AppStoreTrace AppStoreTrace.cfg pass
                  WALK app_store_walk DATA AppStoreTraceData SEED ${seed} STEPS 120)
endforeach()

app_store_tlc(app_store_tlc_trace_faulty_watch AppStoreTrace AppStoreTrace.cfg invariant PROPERTY WatchDurable NODEADLOCK
              WALK app_store_walk DATA AppStoreTraceData SEED 1 STEPS 80 FAULTY watchbefore)
app_store_tlc(app_store_tlc_trace_faulty_ignoremid AppStoreTrace AppStoreTrace.cfg invariant PROPERTY Matches NODEADLOCK
              WALK app_store_walk DATA AppStoreTraceData SEED 1 STEPS 80 FAULTY ignoremid)
