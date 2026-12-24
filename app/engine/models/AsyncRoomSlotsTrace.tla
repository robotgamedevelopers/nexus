------------------------- MODULE AsyncRoomSlotsTrace -------------------------
EXTENDS AsyncRoomSlots, AsyncRoomSlotsTraceData

VARIABLE cursor
allVars == <<cursor, vars>>
Step(r) == IF r.op = "submit" THEN Submit(r.ai, r.needs) ELSE End(r.job)
\* Which waiting job got the slot is the code's to choose: the step is taken to the state it recorded.
Matches == LET r == Trace[cursor] IN n = r.n /\ st = r.st /\ worker = r.worker /\ slot = r.slot
TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1 /\ Step(Trace[cursor'])
         /\ LET r == Trace[cursor'] IN st' = r.st /\ worker' = r.worker /\ slot' = r.slot
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars
=============================================================================
