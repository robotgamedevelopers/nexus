---------------------------- MODULE LiveSwapTrace ----------------------------
(***************************************************************************)
(* One run of LiveSwap (core/tests/live_swap_walk.cpp) is a behaviour of  *)
(* LiveSwap.tla in caller mode. Trace[1] is Init. A later record whose    *)
(* op is "promote" while held is FALSE disagrees with Promote, which sets *)
(* held' = TRUE: Matches fails, and the step stays enabled.               *)
(***************************************************************************)
EXTENDS LiveSwap, LiveSwapTraceData, TLC

VARIABLE cursor
allVars == <<cursor, phase, held, promoted, bricked, cand>>

Step(r) ==
    CASE r.op = "begin"      -> Begin
      [] r.op = "check_pass" -> CheckPass
      [] r.op = "hold"       -> Hold
      [] r.op = "promote"    -> Promote
      [] r.op = "crash"      -> Crash
      [] r.op = "abort"      -> Abort
      [] OTHER               -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ phase = r.phase
    /\ held = r.held
    /\ promoted = r.promoted
    /\ bricked = r.bricked
    /\ cand = r.cand

=============================================================================
