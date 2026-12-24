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

# The session menu (session_menu.h, drop_menu.h): the shipped settings, the other ones, its reversed witnesses, each a
# broken step its property must refuse, and its code's own traces.
app_window_tlc(app_window_tlc_menu AppSessionMenu AppSessionMenu.cfg pass)
app_window_tlc(app_window_tlc_menu_stops AppSessionMenu AppSessionMenuWrap.cfg pass)
foreach(w "click_closes;ClickCloses;AClickLeavesItOpen"
        "any_tab_opens;AnyTabOpens;OpensOnlyOnTheActiveTab"
        "sideways_keeps;SidewaysKeeps;SidewaysIsTheTabsMove"
        "decided_moves;DecidedMoves;DecidedStaysTheMenu"
        "escape_keeps;EscapeKeeps;EscapeCloses"
        "arrows_clamp;ArrowsClamp;ArrowsClampUnlessWrap"
        "arrows_wrap;ArrowsWrap;ArrowsClampUnlessWrap"
        "outside_keeps;OutsideKeeps;PressOffTheRowsCloses"
        "command_switches;CommandSwitches;ShownOnlyByPick"
        "command_opens_top;CommandOpensTop;CommandOpensOnTheShown"
        "escape_picks;EscapePicks;EscapeRestores"
        "other_closes;OtherCloses;OpenIsModal"
        "keyed_loses;KeyedLoses;KeyedAlwaysLit"
        "follow_stays_on_terminal;FollowStaysOnTerminal;MenuUnderTheSelectedAI"
        "follow_forgets;FollowForgets;FollowLastsWhileHeld"
        "follow_switches;FollowSwitches;TabKeyIsStandard"
        "follow_unasked;FollowUnasked;NoFollowUnasked"
        "unlisted_passes;UnlistedPasses;OnlyListedLeave"
        "pass_swallowed;PassSwallowed;PassClosesOnTheAI"
        "tabs_clamp;TabsClamp;TabKeyIsStandard")
    list(GET w 0 name)
    list(GET w 1 module)
    list(GET w 2 property)
    app_window_tlc(app_window_tlc_menu_${name} WAppSessionMenu${module} witnesses/WAppSessionMenu${module}.cfg invariant
                   PROPERTY ${property})
endforeach()
foreach(seed 1 2 3 4 5)
    app_window_tlc(app_window_tlc_menu_trace_${seed} AppSessionMenuTrace AppSessionMenuTrace.cfg pass
                   WALK app_window_session_menu_walk DATA AppSessionMenuTraceData SEED ${seed} STEPS 1000)
endforeach()
foreach(fault sideways click command follow pass told)
    app_window_tlc(app_window_tlc_menu_trace_${fault} AppSessionMenuTrace AppSessionMenuTrace.cfg deadlock
                   WALK app_window_session_menu_walk DATA AppSessionMenuTraceData SEED 1 STEPS 1000 FAULTY ${fault})
endforeach()
