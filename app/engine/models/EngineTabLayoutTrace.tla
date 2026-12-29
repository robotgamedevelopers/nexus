----------------------- MODULE EngineTabLayoutTrace ------------------------
(* The real arrange_tabs' and TabLayoutFile's own steps (app/engine/tab_layout_walk.cpp): what was done, and then the    *)
(* places and the file on the disk as the code left them. Each must be the model's step.                              *)
EXTENDS EngineTabLayout, EngineTabLayoutTraceData

VARIABLE at
tvars == <<open, places, saved, file, left, kept, at>>

Step(r) == /\ CASE r.op = "open" -> Open(r.tab)
                [] r.op = "close" -> Close(r.tab)
                [] r.op = "arrange" -> Arrange(r.rows, r.ok)
                [] r.op = "restart" -> Restart
           /\ places' = r.places /\ file' = r.file
TraceInit == Init /\ at = 0
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ Step(Trace[at + 1])
TraceSpec == TraceInit /\ [][TraceNext]_tvars
Matches == at < Len(Trace) => ENABLED TraceNext
=============================================================================
