------------------------ MODULE EngineTabOrderTrace ------------------------
(* The real TabOrder's and TabStrip's own steps (app/engine/tab_order_walk.cpp): what was done, and then the strip and   *)
(* the file on the disk as the code left them. Each must be the model's step.                                         *)
EXTENDS EngineTabOrder, EngineTabOrderTraceData

VARIABLE at
tvars == <<strip, seen, names, file, left, fresh, at>>

Step(r) == /\ CASE r.op = "roster" -> Roster(r.list)
                [] r.op = "move" -> Move(r.from, r.to, r.ok)
                [] r.op = "restart" -> Restart
           /\ strip' = r.strip /\ file' = r.file
TraceInit == Init /\ at = 0
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ Step(Trace[at + 1])
TraceSpec == TraceInit /\ [][TraceNext]_tvars
Matches == at < Len(Trace) => ENABLED TraceNext
=============================================================================
