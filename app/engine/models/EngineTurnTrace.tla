-------------------------- MODULE EngineTurnTrace --------------------------
EXTENDS EngineTurn, EngineTurnTraceData

VARIABLE cursor
allVars == <<vars, cursor>>
TraceInit == Init /\ cursor = 1
\* Replay uses Step directly so a longer walk is never truncated by Bound.
TraceNext == IF cursor < Len(Trace)
             THEN /\ cursor' = cursor + 1
                  /\ Step(Trace[cursor'].op)
             ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ active = r.active
    /\ owners = r.owners /\ replies = r.replies
    /\ r.nextTurn = Len(owners) + 1
    /\ r.peer = (IF active = 0 THEN FALSE ELSE owners[active] = "peer")
    /\ r.queued = (IF waiting THEN 1 ELSE 0)
    /\ delivered = r.delivered /\ steers = r.steers
=============================================================================
