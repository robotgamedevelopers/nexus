# App A1+A7 TLA+ checks (label model): AppRuntime.tla + AppBroker.tla, reversed witnesses, and traced code walks.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_APP_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_java java)
if(NOT app_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_APP_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

set(app_tlc_script "${PROJECT_SOURCE_DIR}/../core/cmake/tlc.cmake")

function(app_tlc name module cfg expect)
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
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${app_tlc_script})
    if(NEXUS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

# ---- Layer A1: Application Runtime ----
app_tlc(app_tlc_runtime AppRuntime AppRuntime.cfg pass)
app_tlc(app_tlc_runtime_earlyready AppRuntime witnesses/WAppRuntimeEarlyReady.cfg invariant PROPERTY NoEarlyReady)
app_tlc(app_tlc_runtime_badmanifest AppRuntime witnesses/WAppRuntimeBadManifest.cfg invariant PROPERTY ManifestCompat)
app_tlc(app_tlc_runtime_dropdrain AppRuntime witnesses/WAppRuntimeDropDrain.cfg invariant PROPERTY DrainBeforeHandover)
app_tlc(app_tlc_runtime_missedbeat AppRuntime witnesses/WAppRuntimeMissedBeat.cfg invariant PROPERTY LivenessDeadlineEnforced)
app_tlc(app_tlc_runtime_rescueaccept AppRuntime witnesses/WAppRuntimeRescueAccept.cfg invariant PROPERTY RescueChordStripped)

foreach(seed 1 2 3)
    app_tlc(app_tlc_runtime_trace_${seed} AppRuntimeTrace AppRuntimeTrace.cfg pass
            WALK app_runtime_walk DATA AppRuntimeTraceData SEED ${seed} STEPS 400)
endforeach()
app_tlc(app_tlc_runtime_trace_faulty AppRuntimeTrace AppRuntimeTrace.cfg invariant PROPERTY Matches
        WALK app_runtime_walk DATA AppRuntimeTraceData SEED 1 STEPS 400 FAULTY earlyready)

# ---- Layer A7: Security-Hardened PQ MCP Broker ----
app_tlc(app_tlc_broker AppBroker AppBroker.cfg pass)
app_tlc(app_tlc_broker_spoofcaller AppBroker witnesses/WAppBrokerSpoofCaller.cfg invariant PROPERTY CallerNotSpoofed)
app_tlc(app_tlc_broker_nonadminexec AppBroker witnesses/WAppBrokerNonAdminExec.cfg invariant PROPERTY AdminOnlySecretsExec)
app_tlc(app_tlc_broker_unflooredghwrite AppBroker witnesses/WAppBrokerUnflooredGithubWrite.cfg invariant PROPERTY FlooredGithubWrites)
app_tlc(app_tlc_broker_wrongownerkey AppBroker witnesses/WAppBrokerWrongOwnerKey.cfg invariant PROPERTY OwnerScopedKeys)
app_tlc(app_tlc_broker_classicaltls AppBroker witnesses/WAppBrokerClassicalTls.cfg invariant PROPERTY PostQuantumOnly)
app_tlc(app_tlc_broker_unredacted AppBroker witnesses/WAppBrokerUnredactedResult.cfg invariant PROPERTY OutputRedacted)
app_tlc(app_tlc_broker_unaudited AppBroker witnesses/WAppBrokerUnauditedCall.cfg invariant PROPERTY EveryCallAudited)
app_tlc(app_tlc_broker_stealfocus AppBroker witnesses/WAppBrokerStealFocus.cfg invariant PROPERTY NoFocusSteal)

foreach(seed 1 2 3)
    app_tlc(app_tlc_broker_trace_${seed} AppBrokerTrace AppBrokerTrace.cfg pass
            WALK app_broker_walk DATA AppBrokerTraceData SEED ${seed} STEPS 400)
endforeach()
app_tlc(app_tlc_broker_trace_faulty AppBrokerTrace AppBrokerTrace.cfg invariant PROPERTY Matches
        WALK app_broker_walk DATA AppBrokerTraceData SEED 1 STEPS 400 FAULTY unaudited)

# Publication of a completed copy_from download into the user's workspace.
app_tlc(app_tlc_broker_copy BrokerCopy BrokerCopy.cfg pass)
app_tlc(app_tlc_broker_copy_in_place BrokerCopy witnesses/WBrokerCopyInPlace.cfg invariant PROPERTY Recovered)
app_tlc(app_tlc_broker_copy_trace BrokerCopyTrace BrokerCopyTrace.cfg pass
        WALK app_broker_copy_walk DATA BrokerCopyData SEED 1 STEPS 10)
app_tlc(app_tlc_broker_copy_trace_faulty BrokerCopyTrace BrokerCopyTrace.cfg invariant PROPERTY Matches
        WALK app_broker_copy_walk DATA BrokerCopyData SEED 1 STEPS 10 FAULTY truncate)
app_tlc(app_tlc_broker_copy_early_rename BrokerCopy witnesses/WBrokerCopyEarlyRename.cfg invariant PROPERTY Recovered)
app_tlc(app_tlc_broker_copy_no_publication_sync BrokerCopy witnesses/WBrokerCopyNoPublicationSync.cfg invariant PROPERTY Recovered)
foreach(fault early_rename no_publication_sync)
    app_tlc(app_tlc_broker_copy_trace_${fault} BrokerCopyTrace BrokerCopyTrace.cfg invariant PROPERTY Matches
            WALK app_broker_copy_walk DATA BrokerCopyData SEED 1 STEPS 10 FAULTY ${fault})
endforeach()
