---------------------- MODULE VendorConversationTrace ----------------------
\* A walk of the real DriverSessionManager and a harness that keeps conversations by directory
\* (app/drivers/tests/vendor_conversation_walk.cpp), checked step by step against VendorConversation.
EXTENDS VendorConversation, VendorConversationTraceData, TLC, Sequences

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "start" -> Start
      [] r.op = "dir"   -> SetDir(r.arg)
      [] r.op = "send"  -> Send
      [] r.op = "stop"  -> Stop
      [] r.op = "clear" -> Clear
      [] OTHER          -> FALSE

Is(r) ==
    /\ dir = r.dir /\ id = r.id /\ held = r.held /\ made = r.made
    /\ hist = r.hist /\ owed = r.owed /\ alive = r.alive /\ knows = r.knows /\ lost = r.lost
\* Of the model's first states, the one the walk begins in: with none, TLC finds no initial state and fails.
TraceInit == Init /\ cursor = 1 /\ Is(Trace[1])
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == Is(Trace[cursor])
=============================================================================
