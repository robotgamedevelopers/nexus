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
      [] r.op = "ask"   -> Ask
      [] r.op = "stop"  -> Stop
      [] r.op = "lose"  -> Lose
      [] r.op = "clear" -> Clear
      [] OTHER          -> FALSE

Is(r) ==
    /\ dir = r.dir /\ id = r.id /\ held = r.held /\ made = r.made
    /\ hist = r.hist /\ owed = r.owed /\ alive = r.alive /\ knows = r.knows /\ lost = r.lost
    /\ refused = r.refused /\ reached = r.reached
\* The walk's own first state, whatever it is: that it is one of the model's is checked (StartsRight), since with no first state
\* TLC would check nothing and pass.
TraceInit ==
    /\ cursor = 1 /\ dir = Trace[1].dir /\ id = Trace[1].id /\ held = Trace[1].held /\ made = Trace[1].made
    /\ hist = Trace[1].hist /\ owed = Trace[1].owed /\ alive = Trace[1].alive /\ knows = Trace[1].knows
    /\ lost = Trace[1].lost /\ refused = Trace[1].refused /\ reached = Trace[1].reached
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

StartsRight == cursor = 1 => Init
Matches == Is(Trace[cursor])
=============================================================================
