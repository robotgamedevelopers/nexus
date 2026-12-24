------------------------- MODULE EngineWindowPressTrace ------------------------
\* A walk over the real PressOwner (app/engine/window_press_walk.cpp) against the model, step by step.
EXTENDS EngineWindowPress, EngineWindowPressTraceData, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op = "down"   -> Down(r.taken, r.page)
      [] r.op = "move"   -> Move(r.taken, r.page)
      [] r.op = "up"     -> Up(r.taken, r.page)
      [] r.op = "cancel" -> Cancel(FALSE)
      [] r.op = "covered" -> Cancel(TRUE)
      [] r.op = "escape" -> Escape
      [] r.op = "give"   -> Give
      [] OTHER           -> FALSE

TraceInit == Init /\ cursor = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == cursor > 0 =>
    LET r == Trace[cursor] IN
    op = r.op /\ owner = r.owner /\ hover = r.hover /\ to = r.to /\ leave = r.leave
=============================================================================
