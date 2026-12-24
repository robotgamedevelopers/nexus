if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
    message(FATAL_ERROR "APP_WINDOW_MODELS is ON but TLA2TOOLS_JAR ('$ENV{TLA2TOOLS_JAR}') is not tla2tools.jar")
endif()
find_program(app_window_java java)
if(NOT app_window_java AND "$ENV{JAVA}" STREQUAL "")
    message(FATAL_ERROR "APP_WINDOW_MODELS is ON but java is not on PATH")
endif()

function(app_window_tlc name module cfg expect)
    cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY;MODE" "" ${ARGN})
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
        if(T_MODE)
            list(APPEND defs -DMODE=${T_MODE})
        endif()
    endif()
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${PROJECT_SOURCE_DIR}/cmake/tlc.cmake)
    if(APP_WINDOW_TLC_UNCAPPED)
        set(timeout 0)
    else()
        set(timeout 120)
    endif()
    set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT ${timeout})
endfunction()

app_window_tlc(app_window_tlc_lock AppClientLock AppClientLock.cfg pass)
app_window_tlc(app_window_tlc_lock_leak AppClientLock witnesses/WLockContentLeak.cfg invariant PROPERTY ContentOnlyUnlocked)
app_window_tlc(app_window_tlc_lock_stale AppClientLock witnesses/WLockStaleUnlock.cfg invariant PROPERTY UnlockedByAuth)
app_window_tlc(app_window_tlc_lock_idle AppClientLock witnesses/WLockIdleNeverLocks.cfg invariant PROPERTY IdleBelowTimeout)
app_window_tlc(app_window_tlc_lock_norelock AppClientLock witnesses/WLockNoRelock.cfg invariant PROPERTY RelockLocks)
app_window_tlc(app_window_tlc_lock_starlark AppClientLock witnesses/WLockStarlarkDisable.cfg invariant PROPERTY StarlarkCannotDisableLock)

app_window_tlc(app_window_tlc_handover AppWindowHandover AppWindowHandover.cfg pass)
app_window_tlc(app_window_tlc_ho_dropdraft AppWindowHandover witnesses/WHoDropDraft.cfg invariant PROPERTY HandoverPreservesState)
app_window_tlc(app_window_tlc_ho_resetscroll AppWindowHandover witnesses/WHoResetScroll.cfg invariant PROPERTY HandoverPreservesState)
app_window_tlc(app_window_tlc_ho_losetab AppWindowHandover witnesses/WHoLoseTab.cfg invariant PROPERTY HandoverPreservesState)
app_window_tlc(app_window_tlc_ho_corrupt AppWindowHandover witnesses/WHoCorruptApply.cfg invariant PROPERTY NoCorruptCommit)
app_window_tlc(app_window_tlc_ho_lockbypass AppWindowHandover witnesses/WHoLockBypass.cfg invariant PROPERTY HandoverPreservesState)

foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_lock_trace_${seed} AppClientLockTrace AppClientLockTrace.cfg pass
                   WALK app_window_walk DATA AppClientLockTraceData SEED ${seed} STEPS 100 MODE --lock)
    app_window_tlc(app_window_tlc_ho_trace_${seed} AppWindowHandoverTrace AppWindowHandoverTrace.cfg pass
                   WALK app_window_walk DATA AppWindowHandoverTraceData SEED ${seed} STEPS 100 MODE --handover)
endforeach()

app_window_tlc(app_window_tlc_lock_trace_faulty AppClientLockTrace AppClientLockTrace.cfg invariant PROPERTY Matches NODEADLOCK
               WALK app_window_walk DATA AppClientLockTraceData SEED 1 STEPS 1 FAULTY contentleak MODE --lock)
app_window_tlc(app_window_tlc_ho_trace_faulty AppWindowHandoverTrace AppWindowHandoverTrace.cfg invariant PROPERTY Matches NODEADLOCK
               WALK app_window_walk DATA AppWindowHandoverTraceData SEED 1 STEPS 1 FAULTY dropdraft MODE --handover)

app_window_tlc(app_window_tlc_dashboards AppDashboardTabs AppDashboardTabs.cfg pass)
app_window_tlc(app_window_tlc_dash_stale AppDashboardTabs witnesses/WDashStale.cfg invariant PROPERTY ShowsOne)
app_window_tlc(app_window_tlc_dash_reorder AppDashboardTabs witnesses/WDashReorder.cfg invariant PROPERTY OrderKept)
app_window_tlc(app_window_tlc_dash_first AppDashboardTabs witnesses/WDashFirst.cfg invariant PROPERTY GoesBack)
app_window_tlc(app_window_tlc_dash_neighbour AppDashboardTabs witnesses/WDashNeighbour.cfg invariant PROPERTY GoesBack)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_dash_trace_${seed} AppDashboardTabsTrace AppDashboardTabsTrace.cfg pass NODEADLOCK
                   WALK app_dashboard_tabs_walk DATA AppDashboardTabsTraceData SEED ${seed} STEPS 200)
endforeach()
app_window_tlc(app_window_tlc_dash_trace_faulty AppDashboardTabsTrace AppDashboardTabsTrace.cfg invariant PROPERTY Matches
               NODEADLOCK WALK app_dashboard_tabs_walk DATA AppDashboardTabsTraceData SEED 1 STEPS 1 FAULTY forgetactive)

app_window_tlc(app_window_tlc_page_turns AppPageTurns AppPageTurns.cfg pass NODEADLOCK)
app_window_tlc(app_window_tlc_page_stop_early AppPageTurns witnesses/WPageStopEarly.cfg invariant PROPERTY NeverHeld NODEADLOCK)
app_window_tlc(app_window_tlc_page_no_stop AppPageTurns witnesses/WPageNoStop.cfg invariant PROPERTY NeverHeld NODEADLOCK)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_page_turns_trace_${seed} AppPageTurnsTrace AppPageTurnsTrace.cfg pass NODEADLOCK
                   WALK app_page_turns_walk DATA AppPageTurnsTraceData SEED ${seed} STEPS 300)
endforeach()
app_window_tlc(app_window_tlc_page_turns_trace_faulty AppPageTurnsTrace AppPageTurnsTrace.cfg invariant PROPERTY Matches
               NODEADLOCK WALK app_page_turns_walk DATA AppPageTurnsTraceData SEED 1 STEPS 60 FAULTY unstopped)
