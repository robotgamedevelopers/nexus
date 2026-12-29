---------------------- MODULE EngineKeptDashboardTrace ---------------------
(* The real KeptDashboard's own steps, over a real strip and file (app/engine/kept_dashboard_walk.cpp): what was done,   *)
(* and then the tab that shows and the dashboard on the disk. Each must be the model's step.                          *)
EXTENDS EngineKeptDashboard, Sequences, EngineKeptDashboardTraceData

VARIABLE at
tvars == <<open, shows, pend, file, want, at>>

Step(r) == /\ CASE r.op = "server" -> Server(r.tabs, r.shows)
                [] r.op = "choose" -> Choose(r.tab)
                [] r.op = "input" -> Input
                [] r.op = "restart" -> Restart
                [] r.op = "update" -> Update
           /\ shows' = r.shows /\ file' = r.file
TraceInit == Init /\ at = 0
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ Step(Trace[at + 1])
TraceSpec == TraceInit /\ [][TraceNext]_tvars
Matches == at < Len(Trace) => ENABLED TraceNext
=============================================================================
