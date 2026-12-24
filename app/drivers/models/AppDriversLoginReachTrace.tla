--------------------- MODULE AppDriversLoginReachTrace ---------------------
\* Trace check: login_reach_walk drives one Antigravity session of the real DriverSessionManager, the network a flag of the
\* walk's, and records after every step what the session shows.
EXTENDS AppDriversLoginReach, AppDriversLoginReachTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "person"      -> Prompt("p")
      [] r.op = "mail"        -> Prompt("m")
      [] r.op = "refused"     -> Refused(FALSE)
      [] r.op = "cut"         -> Refused(TRUE)
      [] r.op = "unreachable" -> Unreachable
      [] r.op = "reachable"   -> Reachable
      [] r.op = "time"        -> Time
      [] r.op = "retry"       -> Retry
      [] r.op = "opened"      -> Opened
      [] r.op = "done"        -> Done
      [] r.op = "reset"       -> Reset
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN st = r.st /\ boot = r.boot /\ open = r.open /\ q = r.q /\ held = r.held
=============================================================================
