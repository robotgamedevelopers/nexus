------------------------- MODULE CoreOverlayTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real core/window       *)
(* Overlay (core/tests/overlay_walk.cpp) is a behaviour of                 *)
(* CoreOverlay.tla. Each record is a step and the code's own state after   *)
(* it; what the OS chose (a keyboard granted, where a lost one went) and   *)
(* whether a hide faded are the record's.                                  *)
(***************************************************************************)
EXTENDS CoreOverlay, CoreOverlayTraceData, Integers, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches == LET r == Trace[cursor] IN
    /\ visible = r.visible /\ active = r.active /\ keyed = r.keyed /\ armed = r.armed
    /\ veiled = r.veiled /\ fading = r.fading /\ prior = r.prior
    /\ last = [op |-> r.op, act |-> r.act]

Step(r) ==
    /\ CASE r.op = "hotkey"   -> Hotkey
         [] r.op = "present"  -> Present
         [] r.op = "escape"   -> Escape
         [] r.op = "observe"  -> Observe
         [] r.op = "keycheck" -> KeyCheck
         [] r.op = "switch"   -> Switch
         [] r.op = "reveal"   -> Reveal
         [] r.op = "fadeend"  -> FadeEnd
         [] r.op = "lose"     -> Lose
         [] r.op = "click"    -> Click
         [] r.op = "restore"  -> Restore
         [] OTHER             -> FALSE
    /\ active' = r.active
    /\ fading' = r.fading
    /\ r.op = "lose" => prior' = r.prior

TraceInit == Init /\ cursor = 1
TraceNext == \/ /\ cursor < Len(Trace)
                /\ cursor' = cursor + 1
                /\ Step(Trace[cursor'])
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
