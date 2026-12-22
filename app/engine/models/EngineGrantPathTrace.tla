------------------------- MODULE EngineGrantPathTrace -------------------------
(* Binds EngineGrantPath to the real UnifiedServerEngine: app/tests/engine_grant_path_walk.cpp drives
   capability.grant, capability.revoke, a script call that needs the capability, and a restart of the engine,
   and records after every step what the store says each principal holds and what the engine answered. *)
EXTENDS EngineGrantPath, EngineGrantPathTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "issue"   -> Issue(r.rop, r.target)
      [] r.op = "deliver" -> Deliver(r.caller, r.req)
      [] r.op = "use"     -> Use(r.caller)
      [] r.op = "restart" -> Restart
      [] OTHER            -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ held = r.held
    /\ lastOk = r.ok
    /\ Len(reqs) = r.nreq
=============================================================================
