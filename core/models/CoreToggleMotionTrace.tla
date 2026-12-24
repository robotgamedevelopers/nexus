----------------------- MODULE CoreToggleMotionTrace -----------------------
(***************************************************************************)
(* Trace validation: TLC checks that what one run of the real core/window  *)
(* Overlay (core/tests/overlay_walk.cpp) puts on the screen is a behaviour *)
(* of CoreToggleMotion.tla. Each record is a show, reveal, frame or hide   *)
(* and the state after it: the motion's phase, whether the window is on    *)
(* the screen, and the alpha the window has, in 1000ths. The level a       *)
(* reveal or a frame reaches is the record's: time is the code's.          *)
(***************************************************************************)
EXTENDS CoreToggleMotion, CoreToggleMotionTraceData, Integers, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches == LET r == Trace[cursor] IN phase = r.phase /\ onScreen = r.onScreen /\ level = r.level

Step(r) ==
    /\ CASE r.op = "show"   -> Show(r.hotkey, r.timed)
         [] r.op = "reveal" -> Reveal
         [] r.op = "frame"  -> Frame
         [] r.op = "hide"   -> Hide(r.hotkey, r.timed)
         [] OTHER           -> FALSE
    /\ r.op \in {"reveal", "frame"} => level' = r.level

TraceInit == Init /\ cursor = 1
TraceNext == \/ /\ cursor < Len(Trace)
                /\ cursor' = cursor + 1
                /\ Step(Trace[cursor'])
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
