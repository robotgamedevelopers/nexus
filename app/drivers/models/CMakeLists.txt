if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_DRIVERS_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_drivers_java java)
if(NOT app_drivers_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "APP_DRIVERS_MODELS is ON but java is not on PATH")
endif()

function(app_drivers_tlc name module cfg expect)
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
    if(APP_DRIVERS_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

app_drivers_tlc(app_drivers_tlc_model AppDrivers AppDrivers.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_open_failures AppDrivers AppDriversOpenFailures.cfg pass NODEADLOCK)
app_drivers_tlc(app_drivers_tlc_overlapping AppDrivers witnesses/WAppDriversOverlappingTurns.cfg invariant PROPERTY OneTurn)
app_drivers_tlc(app_drivers_tlc_wake_held AppDrivers witnesses/WAppDriversWakeWhileThrottled.cfg invariant PROPERTY NothingSentWhileHeld)
app_drivers_tlc(app_drivers_tlc_admin_zero AppDrivers witnesses/WAppDriversAdminStartZero.cfg invariant PROPERTY AdminStartRespectsZeroQuota)
app_drivers_tlc(app_drivers_tlc_unverified_cli AppDrivers witnesses/WAppDriversUnverifiedCli.cfg invariant PROPERTY VerifiedCliOnly)
app_drivers_tlc(app_drivers_tlc_concurrent_steer AppDrivers witnesses/WAppDriversConcurrentSteer.cfg invariant PROPERTY SteersSerializedFifo)
app_drivers_tlc(app_drivers_tlc_lose_queued AppDrivers witnesses/WAppDriversLoseQueued.cfg invariant PROPERTY NoQueuedPromptLost)
app_drivers_tlc(app_drivers_tlc_open_wipes_steers AppDrivers witnesses/WAppDriversOpenWipesSteers.cfg invariant PROPERTY SteerRecordsKept)
app_drivers_tlc(app_drivers_tlc_phantom_steer AppDrivers witnesses/WAppDriversPhantomSteer.cfg invariant PROPERTY NoPhantomSteer)
app_drivers_tlc(app_drivers_tlc_no_encoded_check AppDrivers witnesses/WAppDriversNoEncodedCheck.cfg invariant PROPERTY QueuedOnlyIfItFits)
app_drivers_tlc(app_drivers_tlc_retry_too_large AppDrivers witnesses/WAppDriversRetryTooLarge.cfg invariant PROPERTY TooLargeNeverKept)
app_drivers_tlc(app_drivers_tlc_submit_skips AppDrivers witnesses/WAppDriversSubmitSkips.cfg invariant PROPERTY OldestFirst)

foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_trace_${seed} AppDriversTrace AppDriversTrace.cfg pass
                    WALK app_drivers_walk DATA AppDriversTraceData SEED ${seed} STEPS 120)
endforeach()

# Faulty C++ walks are rejected by the un-faulted INSTANCE AppDrivers strictly on real production fields.
app_drivers_tlc(app_drivers_tlc_trace_faulty_wake AppDriversTrace AppDriversTrace.cfg deadlock
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY wakewhilethrottled)
app_drivers_tlc(app_drivers_tlc_trace_faulty_admin AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY adminstartzero)
app_drivers_tlc(app_drivers_tlc_trace_unverified_cli AppDriversTrace AppDriversTrace.cfg pass
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY unverifiedcli)
app_drivers_tlc(app_drivers_tlc_trace_faulty_return AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY lostturnreturn)
app_drivers_tlc(app_drivers_tlc_trace_faulty_preempt AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY cancelonpreempt)
app_drivers_tlc(app_drivers_tlc_trace_faulty_kill_child AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY ignorekillsubagent)
app_drivers_tlc(app_drivers_tlc_trace_faulty_steer_fifo AppDriversTrace AppDriversTrace.cfg invariant PROPERTY Matches NODEADLOCK
                WALK app_drivers_walk DATA AppDriversTraceData SEED 1 STEPS 80 FAULTY concurrentsteer)

# The Grok child batch (nexus_child_batch, app/drivers/grok_batch.h), ported with v1's model (main 1.0.73, #2054).
app_drivers_tlc(app_drivers_tlc_grok_batch GrokChildBatch GrokChildBatch.cfg pass)
app_drivers_tlc(app_drivers_tlc_grok_batch_restart_wipes GrokChildBatch witnesses/WGrokBatchRestartWipes.cfg invariant PROPERTY NoSilentLoss)
app_drivers_tlc(app_drivers_tlc_grok_batch_malformed_session GrokChildBatch witnesses/WGrokBatchMalformedSession.cfg invariant PROPERTY WorkersCanRun)
app_drivers_tlc(app_drivers_tlc_grok_batch_no_sweep GrokChildBatch witnesses/WGrokBatchNoSweep.cfg invariant PROPERTY NoOrphanChild)
app_drivers_tlc(app_drivers_tlc_grok_batch_cleared_reason GrokChildBatch witnesses/WGrokBatchClearedReason.cfg invariant PROPERTY ReasonIsCause)
foreach(seed 1 2 3)
    app_drivers_tlc(app_drivers_tlc_grok_batch_trace_${seed} GrokChildBatchTrace GrokChildBatchTrace.cfg pass
                    WALK app_drivers_grok_batch_walk DATA GrokChildBatchTraceData SEED ${seed} STEPS 300)
endforeach()
# Faulty C++ walks: the un-faulted model must reject each (TraceMatches, or a step the spec cannot take).
foreach(fault no-persist clear-reason no-sweep malformed cancel-unstarted)
    app_drivers_tlc(app_drivers_tlc_grok_batch_trace_faulty_${fault} GrokChildBatchTrace GrokChildBatchTrace.cfg
                    invariant PROPERTY TraceMatches
                    WALK app_drivers_grok_batch_walk DATA GrokChildBatchTraceData SEED 1 STEPS 300 FAULTY ${fault})
endforeach()

# Keeping each vendor CLI up to date (app/drivers/vendor_update.h), v1.0.80's HarnessUpdate.tla extended with the first
# look, an install that leaves no version, and a stop in the middle of a step.
foreach(cfg VendorUpdate VendorUpdateCeiling VendorUpdateLatest VendorUpdatePinned VendorUpdateInPlace)
    string(TOLOWER ${cfg} lower)
    app_drivers_tlc(app_drivers_tlc_${lower} VendorUpdate ${cfg}.cfg pass)
endforeach()
# Reversed witnesses: each planted fault must be refused by the invariant it breaks.
foreach(pair Busy:NeverCut Keep:NoBreakerKept NoBack:AlwaysAVersion Retry:BrokenOnce RetryLatest:BrokenOnce
             Rate:NotEarly NoPin:TurnsOnGood CrashPin:TurnsOnGood Ceiling:UnderCeiling
             InPlaceBusy:TurnsKeepTheirFile)
    string(REPLACE ":" ";" parts ${pair})
    list(GET parts 0 fault)
    list(GET parts 1 invariant)
    string(TOLOWER ${fault} lower)
    app_drivers_tlc(app_drivers_tlc_vendor_update_witness_${lower} VendorUpdate witnesses/WVendorUpdate${fault}.cfg
                    invariant PROPERTY ${invariant})
endforeach()
# Seeds from 100 walk nexus's own copy of Codex (own_copy: its fetch places, update() switches the link): 102, 112 and
# 118 with the program a file of its own at first (102 also stops mid-step and leaves no version once, 112 stops), 103
# a link that goes back from a version once.
foreach(seed 1 2 3 4 5 6 7 8 102 103 112 118)
    app_drivers_tlc(app_drivers_tlc_vendor_update_trace_${seed} VendorUpdateTrace VendorUpdateTrace.cfg pass
                    WALK app_drivers_vendor_update_walk DATA VendorUpdateTraceData SEED ${seed} STEPS 200)
endforeach()
# nopin on nexus's own copy whose program is a file: unpinned, a start runs the version on trial through the new link.
app_drivers_tlc(app_drivers_tlc_vendor_update_trace_faulty_nopin_own VendorUpdateTrace VendorUpdateTrace.cfg deadlock
                WALK app_drivers_vendor_update_walk DATA VendorUpdateTraceData SEED 102 STEPS 200 FAULTY nopin)
# Faulty C++ walks: the un-faulted model must reject each (a step it cannot take to the code's state).
foreach(fault busy keep nopin rate crashpin)
    app_drivers_tlc(app_drivers_tlc_vendor_update_trace_faulty_${fault} VendorUpdateTrace VendorUpdateTrace.cfg deadlock
                    WALK app_drivers_vendor_update_walk DATA VendorUpdateTraceData SEED 1 STEPS 200 FAULTY ${fault})
endforeach()
# noback leaves the program answering nothing, after which few steps can happen: a shorter walk.
app_drivers_tlc(app_drivers_tlc_vendor_update_trace_faulty_noback VendorUpdateTrace VendorUpdateTrace.cfg deadlock
                WALK app_drivers_vendor_update_walk DATA VendorUpdateTraceData SEED 1 STEPS 40 FAULTY noback)

# The server's half of it (app/drivers/vendor_update_service.h): one step at a time, the pin set and the book saved
# before the job, the start gate, a stop at any point, a book that does not read.
app_drivers_tlc(app_drivers_tlc_vendor_update_service VendorUpdateService VendorUpdateService.cfg pass)
# Reversed witnesses: each planted fault must be refused by the invariant it breaks.
foreach(pair SubmitFirst:SavedBeforeJob PinLate:StartsOnGood InPlacePin:StartsOnGood FreshBook:NoFreshBook
             AbortLifts:StartsOnGood TwoRun:OneAtATime)
    string(REPLACE ":" ";" parts ${pair})
    list(GET parts 0 fault)
    list(GET parts 1 invariant)
    string(TOLOWER ${fault} lower)
    app_drivers_tlc(app_drivers_tlc_vendor_update_service_witness_${lower} VendorUpdateService
                    witnesses/WVendorUpdateService${fault}.cfg invariant PROPERTY ${invariant})
endforeach()
foreach(seed 1 2 3 4 5 6 7 8)
    app_drivers_tlc(app_drivers_tlc_vendor_update_service_trace_${seed} VendorUpdateServiceTrace
                    VendorUpdateServiceTrace.cfg pass
                    WALK app_drivers_vendor_update_service_walk DATA VendorUpdateServiceTraceData SEED ${seed} STEPS 200)
endforeach()
# Faulty C++ walks (each fault in the walk's own hooks and fakes, none in Service): the un-faulted model must reject
# each (a record no step of the spec reaches).
foreach(fault submitfirst pinlate inplacepin freshbook)
    app_drivers_tlc(app_drivers_tlc_vendor_update_service_trace_faulty_${fault} VendorUpdateServiceTrace
                    VendorUpdateServiceTrace.cfg deadlock
                    WALK app_drivers_vendor_update_service_walk DATA VendorUpdateServiceTraceData SEED 1 STEPS 120
                    FAULTY ${fault})
endforeach()
