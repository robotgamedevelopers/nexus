-------------------------- MODULE FramePacerTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one run of the real FramePacer        *)
(* (core/tests/frame_pacer_walk.cpp) is a behaviour of FramePacer.tla      *)
(* (Mode "pacer").                                                         *)
(***************************************************************************)
EXTENDS FramePacer, FramePacerTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "tick"   -> DisplayTick
      [] r.op = "take"   -> Take
      [] r.op = "answer" -> Answer(r.answered, r.kind)
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ due = r.due
    /\ inFlight = r.inFlight
    /\ hasSurface = r.hasSurface
=============================================================================
