------------------------ MODULE EngineWindowLinkTrace ------------------------
\* A walk over the real WindowLink (app/engine/window_link_walk.cpp) against the model, step by step.
EXTENDS EngineWindowLink, EngineWindowLinkTraceData
VARIABLE cursor
allVars == <<cursor, vars>>
Do(r) == CASE r.op = "follow" -> Follow [] r.op = "reads" -> Reads [] r.op = "says" -> Says
           [] r.op = "hears" -> Hears [] OTHER -> FALSE
TraceInit == Init /\ cursor = 1
TraceNext == \/ cursor < Len(Trace) /\ cursor' = cursor + 1 /\ Do(Trace[cursor'])
             \/ cursor = Len(Trace) /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
Matches == LET r == Trace[cursor] IN r.passes = (owed = 0) /\ r.window = window /\ r.heard = passed[2]
=============================================================================
