------------------------ MODULE EngineWindowStillTrace ------------------------
\* A walk over the real WindowHost (app/engine/window_still_walk.cpp), what each frame came to, against the model.
EXTENDS EngineWindowStill, EngineWindowStillTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op \in Sources    -> Change(r.op)
      [] r.op = "animate"    -> Animate(TRUE)
      [] r.op = "settle"     -> Animate(FALSE)
      [] r.op = "frame"      -> Frame(TRUE)
      [] r.op = "frame_must" -> Frame(FALSE)
      [] r.op = "aside"      -> Aside
      [] OTHER               -> FALSE

TraceInit == Init /\ cursor = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Before
         /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == cursor > 0 => (op = Trace[cursor].op /\ drawn = Trace[cursor].drawn)
=============================================================================
