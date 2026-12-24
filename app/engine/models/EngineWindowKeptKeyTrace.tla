------------------------ MODULE EngineWindowKeptKeyTrace -----------------------
\* A walk over the real KeptKey (app/engine/window_kept_key_walk.cpp) against the model, step by step.
EXTENDS EngineWindowKeptKey, EngineWindowKeptKeyTraceData, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Do(r) ==
    CASE r.op = "down" -> Down(r.what, r.repeat, r.button)
      [] r.op = "text" -> Text(r.what)
      [] r.op = "up"   -> Up(r.what)
      [] r.op = "blur" -> Blur
      [] OTHER         -> FALSE

TraceInit == Init /\ cursor = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Do(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == cursor > 0 =>
    LET r == Trace[cursor] IN op = r.op /\ held = r.held /\ types = r.types /\ dropped = r.dropped
=============================================================================
