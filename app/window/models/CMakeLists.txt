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

# What a press shows ahead of the server (pressed_prompts.h): PressedLook.tla, its reversed witnesses, and the traces of
# the real shell over the real sync and outbox (tests/pressed_look_walk.cpp).
app_window_tlc(app_window_tlc_pressed PressedLook PressedLook.cfg pass)
app_window_tlc(app_window_tlc_pressed_stopgrey PressedLook witnesses/WPressedStopGrey.cfg invariant PROPERTY GreyFromServerIdle)
app_window_tlc(app_window_tlc_pressed_stays PressedLook witnesses/WPressedSendStays.cfg invariant PROPERTY PressEndsWhenHeld)
app_window_tlc(app_window_tlc_pressed_gone PressedLook witnesses/WPressedGoneStays.cfg invariant PROPERTY PressEndsWhenHeld)
app_window_tlc(app_window_tlc_pressed_late PressedLook witnesses/WPressedSendLate.cfg invariant PROPERTY PressedIsNeverGrey)
app_window_tlc(app_window_tlc_pressed_ack PressedLook witnesses/WPressedAckEnds.cfg invariant PROPERTY PressEndsNoSooner)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_pressed_trace_${seed} PressedLookTrace PressedLookTrace.cfg pass
                   WALK app_window_pressed_look_walk DATA PressedLookTraceData SEED ${seed} STEPS 300)
endforeach()
app_window_tlc(app_window_tlc_pressed_trace_faulty PressedLookTrace PressedLookTrace.cfg deadlock
               WALK app_window_pressed_look_walk DATA PressedLookTraceData SEED 1 STEPS 300 FAULTY ackends)

# The prompt (composer.h): AppComposer.tla, its reversed witnesses, and the traces of the real draft, sent prompts and
# handover (tests/composer_walk.cpp).
app_window_tlc(app_window_tlc_composer AppComposer AppComposer.cfg pass)
app_window_tlc(app_window_tlc_composer_holdover AppComposer witnesses/WComposerHoldOver.cfg invariant PROPERTY InOnePlace)
app_window_tlc(app_window_tlc_composer_keepheld AppComposer witnesses/WComposerKeepHeld.cfg invariant PROPERTY InOnePlace)
app_window_tlc(app_window_tlc_composer_droprefused AppComposer witnesses/WComposerDropRefused.cfg invariant PROPERTY InOnePlace)
app_window_tlc(app_window_tlc_composer_refusedfirst AppComposer witnesses/WComposerRefusedFirst.cfg invariant PROPERTY HeldInOrder)
app_window_tlc(app_window_tlc_composer_returnedlast AppComposer witnesses/WComposerReturnedLast.cfg invariant PROPERTY HeldInOrder)
app_window_tlc(app_window_tlc_composer_reopen AppComposer witnesses/WComposerReopenForgets.cfg invariant PROPERTY InOnePlace)
app_window_tlc(app_window_tlc_composer_answer AppComposer witnesses/WComposerAnswerEnds.cfg invariant PROPERTY NeverOffScreen)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_composer_trace_${seed} AppComposerTrace AppComposerTrace.cfg pass
                   WALK app_window_composer_walk DATA AppComposerTraceData SEED ${seed} STEPS 300)
endforeach()
app_window_tlc(app_window_tlc_composer_trace_faulty AppComposerTrace AppComposerTrace.cfg deadlock
               WALK app_window_composer_walk DATA AppComposerTraceData SEED 1 STEPS 300 FAULTY answerends)

# The page's scroller (scroll_glide.h; v1.0.80 models/Glide.tla): the spec on its small instance, its reversed witnesses,
# the code's traces, and two faulty scrollers whose traces no step of the spec reaches.
app_window_tlc(app_window_tlc_glide MCGlide MCGlide.cfg pass)
app_window_tlc(app_window_tlc_glide_jump_back WGlideJumpBack witnesses/WGlideJumpBack.cfg action PROPERTY NeverBack)
app_window_tlc(app_window_tlc_glide_clamp_top WGlideClampTop witnesses/WGlideClampTop.cfg invariant PROPERTY InRange)
app_window_tlc(app_window_tlc_glide_pad_keeps WGlidePadKeeps witnesses/WGlidePadKeeps.cfg action PROPERTY PadStops)
app_window_tlc(app_window_tlc_glide_lost_key_up WGlideLostKeyUp witnesses/WGlideLostKeyUp.cfg liveness)
app_window_tlc(app_window_tlc_glide_spring_inside WGlideSpringInside witnesses/WGlideSpringInside.cfg invariant
               PROPERTY SpringAtEnd)
app_window_tlc(app_window_tlc_glide_spring_forever WGlideSpringForever witnesses/WGlideSpringForever.cfg liveness)
app_window_tlc(app_window_tlc_glide_no_spring WGlideNoSpring witnesses/WGlideNoSpring.cfg action PROPERTY LetGoSprings)
app_window_tlc(app_window_tlc_glide_stray_band WGlideStrayBand witnesses/WGlideStrayBand.cfg invariant
               PROPERTY NoStrayBand)
foreach(seed 1 2 3 4 5)
    app_window_tlc(app_window_tlc_glide_trace_${seed} GlideTrace GlideTrace.cfg pass
                   WALK app_window_glide_walk DATA GlideTraceData SEED ${seed} STEPS 1000)
endforeach()
app_window_tlc(app_window_tlc_glide_trace_faulty_keyup GlideTrace GlideTrace.cfg deadlock
               WALK app_window_glide_walk DATA GlideTraceData SEED 1 STEPS 1000 FAULTY keyup)
app_window_tlc(app_window_tlc_glide_trace_faulty_pan_end GlideTrace GlideTrace.cfg deadlock
               WALK app_window_glide_walk DATA GlideTraceData SEED 1 STEPS 1000 FAULTY pan-end)

# Find's cursor over a growing transcript (transcript_find.h; v1.0.80 models/FindCursor.tla).
app_window_tlc(app_window_tlc_find_cursor FindCursor FindCursor.cfg pass)
app_window_tlc(app_window_tlc_find_cursor_ordinal FindCursor witnesses/WFindOrdinal.cfg action PROPERTY Stable)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_find_cursor_trace_${seed} FindCursorTrace FindCursorTrace.cfg pass
                   WALK app_window_find_walk DATA FindCursorTraceData SEED ${seed} STEPS 600)
endforeach()
app_window_tlc(app_window_tlc_find_cursor_trace_faulty FindCursorTrace FindCursorTrace.cfg invariant
               PROPERTY TraceMatches WALK app_window_find_walk DATA FindCursorTraceData SEED 1 STEPS 400 FAULTY ordinal)

# The image menu's gesture (image_menu.h; v1.0.80 models/ImageMenu.tla); image_menu_copies shows a copy is reachable.
app_window_tlc(app_window_tlc_image_menu ImageMenu ImageMenu.cfg pass)
app_window_tlc(app_window_tlc_image_menu_copies ImageMenu witnesses/WImageMenuCopies.cfg invariant PROPERTY NoCopy)
app_window_tlc(app_window_tlc_image_menu_open_copies ImageMenu witnesses/WImageMenuOpenCopies.cfg invariant
               PROPERTY OpenCopiesNothing)
app_window_tlc(app_window_tlc_image_menu_off_press ImageMenu witnesses/WImageMenuOffPressPasses.cfg invariant
               PROPERTY PressWhileShownIsTaken)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_image_menu_trace_${seed} ImageMenuTrace ImageMenuTrace.cfg pass
                   WALK app_window_image_menu_walk DATA ImageMenuTraceData SEED ${seed} STEPS 1000)
endforeach()
foreach(fault open-copies off-press-passes)
    app_window_tlc(app_window_tlc_image_menu_trace_faulty_${fault} ImageMenuTrace ImageMenuTrace.cfg invariant
                   PROPERTY Matches WALK app_window_image_menu_walk DATA ImageMenuTraceData SEED 1 STEPS 400
                   FAULTY ${fault})
endforeach()

# The transcript's items (transcript_items.h): the spec in both of hide mode's states, its reversed witnesses, the code's
# traces, and one whose switches the code is not told of, so that they stack.
app_window_tlc(app_window_tlc_items AppTranscriptItems AppTranscriptItems.cfg pass)
app_window_tlc(app_window_tlc_items_all AppTranscriptItems AppTranscriptItemsAll.cfg pass)
app_window_tlc(app_window_tlc_items_stack AppTranscriptItems witnesses/WItemsStack.cfg invariant PROPERTY NoStack)
app_window_tlc(app_window_tlc_items_noshift AppTranscriptItems witnesses/WItemsNoShift.cfg invariant PROPERTY HeldNames)
app_window_tlc(app_window_tlc_items_nouncut AppTranscriptItems witnesses/WItemsNoUncut.cfg invariant PROPERTY PiecesWhole)
app_window_tlc(app_window_tlc_items_notrim AppTranscriptItems witnesses/WItemsNoTrim.cfg invariant PROPERTY HeldNames)
app_window_tlc(app_window_tlc_items_regive AppTranscriptItems witnesses/WItemsRegive.cfg invariant PROPERTY PiecesWhole)
foreach(seed 1 2 3 4)
    app_window_tlc(app_window_tlc_items_trace_${seed} AppTranscriptItemsTrace AppTranscriptItemsTrace.cfg pass
                   WALK app_window_transcript_items_walk DATA AppTranscriptItemsTraceData SEED ${seed} STEPS 400)
endforeach()
app_window_tlc(app_window_tlc_items_trace_faulty AppTranscriptItemsTrace AppTranscriptItemsTrace.cfg deadlock
               WALK app_window_transcript_items_walk DATA AppTranscriptItemsTraceData SEED 1 STEPS 400 FAULTY switch)

# The images AI replies name by path (transcript.h ReplyImageCache): v1's model, its three reversed witnesses, and the
# walk over the real cache.
app_window_tlc(app_window_tlc_reply_images AppReplyImages AppReplyImages.cfg pass)
app_window_tlc(app_window_tlc_reply_images_norecheck AppReplyImages witnesses/WReplyImagesNoRecheck.cfg invariant PROPERTY ShownOnlyAllowed)
app_window_tlc(app_window_tlc_reply_images_nocap AppReplyImages witnesses/WReplyImagesNoCap.cfg invariant PROPERTY InFlightBound)
app_window_tlc(app_window_tlc_reply_images_endless AppReplyImages witnesses/WReplyImagesEndlessRetry.cfg liveness PROPERTY NeverSilent)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_reply_images_trace_${seed} AppReplyImagesTrace AppReplyImagesTrace.cfg pass
                   WALK app_window_reply_images_walk DATA AppReplyImagesTraceData SEED ${seed} STEPS 300)
endforeach()
app_window_tlc(app_window_tlc_reply_images_trace_faulty AppReplyImagesTrace AppReplyImagesTrace.cfg invariant PROPERTY Matches NODEADLOCK
               WALK app_window_reply_images_walk DATA AppReplyImagesTraceData SEED 1 STEPS 300 FAULTY keepsunseen)

# The prompt's history (prompt_history.h; v1.0.80 models/PromptHistory.tla): the traces are the real shell's, its keys, its
# drafts and its list (tests/prompt_history_walk.cpp).
app_window_tlc(app_window_tlc_prompt_history PromptHistory PromptHistory.cfg pass)
app_window_tlc(app_window_tlc_prompt_history_edit PromptHistory witnesses/WPromptHistoryEdit.cfg invariant PROPERTY EditEnds)
app_window_tlc(app_window_tlc_prompt_history_overwrite PromptHistory witnesses/WPromptHistoryOverwrite.cfg action
               PROPERTY NeverOverDraft)
app_window_tlc(app_window_tlc_prompt_history_range PromptHistory witnesses/WPromptHistoryRange.cfg invariant PROPERTY InRange)
app_window_tlc(app_window_tlc_prompt_history_wrap PromptHistory witnesses/WPromptHistoryWrap.cfg action PROPERTY NoWrap)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_prompt_history_trace_${seed} PromptHistoryTrace PromptHistoryTrace.cfg pass
                   WALK app_window_prompt_history_walk DATA PromptHistoryTraceData SEED ${seed} STEPS 300)
endforeach()
app_window_tlc(app_window_tlc_prompt_history_trace_faulty PromptHistoryTrace PromptHistoryTrace.cfg invariant PROPERTY TraceMatches
               WALK app_window_prompt_history_walk DATA PromptHistoryTraceData SEED 1 STEPS 300 FAULTY overwrite)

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
               NODEADLOCK WALK app_dashboard_tabs_walk DATA AppDashboardTabsTraceData SEED 1 STEPS 20 FAULTY forgetactive)

app_window_tlc(app_window_tlc_page_turns AppPageTurns AppPageTurns.cfg pass NODEADLOCK)
app_window_tlc(app_window_tlc_page_stop_early AppPageTurns witnesses/WPageStopEarly.cfg invariant PROPERTY NeverHeld NODEADLOCK)
app_window_tlc(app_window_tlc_page_no_stop AppPageTurns witnesses/WPageNoStop.cfg invariant PROPERTY NeverHeld NODEADLOCK)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_page_turns_trace_${seed} AppPageTurnsTrace AppPageTurnsTrace.cfg pass NODEADLOCK
                   WALK app_page_turns_walk DATA AppPageTurnsTraceData SEED ${seed} STEPS 300)
endforeach()
app_window_tlc(app_window_tlc_page_turns_trace_faulty AppPageTurnsTrace AppPageTurnsTrace.cfg invariant PROPERTY Matches
               NODEADLOCK WALK app_page_turns_walk DATA AppPageTurnsTraceData SEED 1 STEPS 60 FAULTY unstopped)

# The "Disconnected" card (../disconnected.h): v1.0.80's model, its witnesses, and the walk over the carried code.
app_window_tlc(app_window_tlc_disconnected Disconnected Disconnected.cfg pass NODEADLOCK)
app_window_tlc(app_window_tlc_disconnected_blink WDisconnectedBlink witnesses/WDisconnectedBlink.cfg action PROPERTY NoBlink NODEADLOCK)
app_window_tlc(app_window_tlc_disconnected_nograce WDisconnectedNoGrace witnesses/WDisconnectedNoGrace.cfg action PROPERTY NoFlash NODEADLOCK)
app_window_tlc(app_window_tlc_disconnected_sticky WDisconnectedSticky witnesses/WDisconnectedSticky.cfg liveness NODEADLOCK)
app_window_tlc(app_window_tlc_disconnected_terminal WDisconnectedTerminal witnesses/WDisconnectedTerminal.cfg invariant PROPERTY TerminalsFree NODEADLOCK)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_disconnected_trace_${seed} DisconnectedTrace DisconnectedTrace.cfg pass
                   WALK app_window_disconnected_walk DATA DisconnectedTraceData SEED ${seed} STEPS 600)
endforeach()
# A step the model cannot take is the end of the trace's behaviour: a deadlock.
app_window_tlc(app_window_tlc_disconnected_trace_no_grace DisconnectedTrace DisconnectedTrace.cfg deadlock
               WALK app_window_disconnected_walk DATA DisconnectedTraceData SEED 1 STEPS 600 FAULTY no-grace)
app_window_tlc(app_window_tlc_disconnected_trace_terminal DisconnectedTrace DisconnectedTrace.cfg deadlock
               WALK app_window_disconnected_walk DATA DisconnectedTraceData SEED 1 STEPS 600 FAULTY terminal)

# The window's own line, per conversation (app/window/problem_lines.h), over the real shell (tests/problem_lines_walk.cpp).
app_window_tlc(app_window_tlc_problem_lines ProblemLines ProblemLines.cfg pass)
app_window_tlc(app_window_tlc_problem_lines_global ProblemLines witnesses/WProblemLinesGlobal.cfg invariant PROPERTY DrawnIsOwn)
app_window_tlc(app_window_tlc_problem_lines_send ProblemLines witnesses/WProblemLinesSendClears.cfg invariant PROPERTY NoneLost)
app_window_tlc(app_window_tlc_problem_lines_sticks ProblemLines witnesses/WProblemLinesSticks.cfg invariant PROPERTY NoneLost)
foreach(seed 1 2 3)
    app_window_tlc(app_window_tlc_problem_lines_trace_${seed} ProblemLinesTrace ProblemLinesTrace.cfg pass NODEADLOCK
                   WALK app_window_problem_lines_walk DATA ProblemLinesTraceData SEED ${seed} STEPS 300)
endforeach()
app_window_tlc(app_window_tlc_problem_lines_trace_bad ProblemLinesTrace ProblemLinesTrace.cfg invariant PROPERTY Matches NODEADLOCK
               WALK app_window_problem_lines_walk DATA ProblemLinesTraceData SEED 1 STEPS 300 FAULTY sticks)
