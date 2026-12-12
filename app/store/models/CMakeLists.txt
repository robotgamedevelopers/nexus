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

foreach(seed 1 2 3)
    app_store_tlc(app_store_tlc_trace_${seed} AppStoreTrace AppStoreTrace.cfg pass
                  WALK app_store_walk DATA AppStoreTraceData SEED ${seed} STEPS 120)
endforeach()

app_store_tlc(app_store_tlc_trace_faulty_watch AppStoreTrace AppStoreTrace.cfg invariant PROPERTY WatchDurable NODEADLOCK
              WALK app_store_walk DATA AppStoreTraceData SEED 1 STEPS 80 FAULTY watchbefore)
app_store_tlc(app_store_tlc_trace_faulty_ignoremid AppStoreTrace AppStoreTrace.cfg invariant PROPERTY Matches NODEADLOCK
              WALK app_store_walk DATA AppStoreTraceData SEED 1 STEPS 80 FAULTY ignoremid)

# This fixed walk checks coverage in TLC. Require a nonempty trace here so
# removing a flush reaches the durability invariant even with one fewer cut.
app_store_tlc(app_store_tlc_first_open FirstOpen FirstOpen.cfg pass
              WALK app_store_first_open DATA FirstOpenData SEED 1 STEPS 1)
app_store_tlc(app_store_tlc_first_open_no_parent FirstOpen witnesses/WFirstOpenNoParent.cfg invariant
              PROPERTY FirstAckDurable WALK app_store_first_open DATA FirstOpenData SEED 1 STEPS 1 FAULTY parent)
app_store_tlc(app_store_tlc_first_open_no_replay FirstOpen witnesses/WFirstOpenNoReplay.cfg invariant
              PROPERTY ReplayDurable WALK app_store_first_open DATA FirstOpenData SEED 1 STEPS 1 FAULTY replay)
