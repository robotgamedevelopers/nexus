----------------------- MODULE AppDashboardTabsTrace -----------------------
(* The real strip's own steps (app/window/tests/dashboard_tabs_walk.cpp): each record is what was done and the strip and *)
(* active tab the code then had; each must be a step of the model with that argument.                                  *)
EXTENDS AppDashboardTabs, TLC, AppDashboardTabsTraceData

VARIABLE at
tvars == <<strip, active, seen, asked, before, at>>

TraceInit == Init /\ at = 0
Step(r) == /\ CASE r.op = "list" -> List(r.list)
                [] r.op = "choose" -> Choose(r.tab)
                [] r.op = "move" -> Move(r.from, r.to)
                [] r.op = "arrive" -> Arrive(r.tab)
                [] r.op = "leave" -> Leave(r.tab)
           /\ strip' = r.strip /\ active' = r.active /\ seen' = r.seen
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ Step(Trace[at + 1])
TraceSpec == TraceInit /\ [][TraceNext]_tvars
\* A record the model has no step for leaves the trace unfinished with nothing to do.
Matches == at < Len(Trace) => ENABLED TraceNext
Done == at = Len(Trace)
=============================================================================
