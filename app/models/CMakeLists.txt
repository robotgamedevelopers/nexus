# App runtime, broker and engine jobs TLA+ checks (label model): AppRuntime.tla + AppBroker.tla + AppJobsTrace.tla, reversed witnesses, and traced code walks.
if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "NEXUS_APP_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_java java)
if(NOT app_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "NEXUS_APP_MODELS is ON but there is no java on PATH (or JAVA)")
endif()

set(app_tlc_script "${PROJECT_SOURCE_DIR}/../core/cmake/tlc.cmake")

function(app_tlc name module cfg expect)
    cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY;MODELS" "" ${ARGN})
    if(NOT T_MODELS)
        set(T_MODELS "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/work/${name} -DMODELS=${T_MODELS}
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

# Replay the engine's own process and restart observations. The standalone jobs walk
# exercises a different caller. Each replay has its own working directory and data file.
if(TARGET app_engine_jobs_walk)
    set(engine_jobs_trace MODELS "${CMAKE_CURRENT_SOURCE_DIR}/../jobs/models"
                          WALK app_engine_jobs_walk DATA AppJobsTraceData)
    foreach(seed 1 2 3)
        app_tlc(app_tlc_engine_jobs_trace_${seed} AppJobsTrace AppJobsTrace.cfg pass
                ${engine_jobs_trace} SEED ${seed} STEPS 250)
    endforeach()
    app_tlc(app_tlc_engine_jobs_trace_faulty AppJobsTrace AppJobsTrace.cfg deadlock
            ${engine_jobs_trace} SEED 1 STEPS 1 FAULTY overcapacity)
endif()
