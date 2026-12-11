--------------------------- MODULE RescueViewTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real core/rescue       *)
(* RescueSession (core/tests/rescue_walk.cpp) is a valid behaviour of      *)
(* RescueView.tla (Mode "rescue").                                         *)
(***************************************************************************)
EXTENDS RescueView, RescueViewTraceData, TLC

VARIABLES cursor, traceOk
allVars == <<cursor, traceOk, vars>>

Step(r) ==
    CASE r.op = "ActivateByChord"     -> ActivateByChord
      [] r.op = "ActivateNoGoodBuild" -> ActivateNoGoodBuild
      [] r.op = "ActivateCrashLoop"   -> ActivateCrashLoop
      [] r.op = "AppRecovered"        -> AppRecovered
      [] r.op = "RecoverToApp"        -> RecoverToApp
      [] r.op = "ToggleCloseByChord"  -> ToggleCloseByChord
      [] r.op = "RouteInput"          -> RouteInput
      [] r.op = "FeedPty"             -> ((FeedChar \/ FeedNewline) /\ cursorRow' = r.cursorRow /\ cursorCol' = r.cursorCol /\ pendingWrap' = r.pendingWrap)
      [] r.op = "EnterAlt"            -> EnterAlt
      [] r.op = "LeaveAlt"            -> LeaveAlt
      [] r.op = "ScrollViewUp"        -> ScrollViewUp
      [] r.op = "ScrollViewDown"      -> ScrollViewDown
      [] r.op = "Resize"              -> Resize(r.rows, r.cols)
      [] r.op = "OscChunk"            -> OscChunk
      [] r.op = "OscTerminate"        -> OscTerminate
      [] OTHER                        -> FALSE

TraceInit == Init /\ cursor = 1 /\ traceOk = TRUE
TraceNext == IF cursor < Len(Trace)
    THEN LET r == Trace[cursor + 1] IN
         /\ cursor' = cursor + 1
         /\ IF ENABLED Step(r)
            THEN /\ Step(r)
                 /\ traceOk' = traceOk
            ELSE /\ UNCHANGED vars
                 /\ traceOk' = FALSE
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ traceOk
    /\ RescueSafety
    /\ mode = r.mode
    /\ trigger = r.trigger
    /\ screen = r.screen
    /\ rows = r.rows
    /\ cols = r.cols
    /\ scrollback = r.scrollback
    /\ viewOffset = r.viewOffset
    /\ cursorRow = r.cursorRow
    /\ cursorCol = r.cursorCol
    /\ pendingWrap = r.pendingWrap
    /\ ptyOpen = r.ptyOpen
    /\ goodBuildReady = r.goodBuildReady
    /\ oscState = r.oscState
    /\ oscBytes = r.oscBytes
=============================================================================
