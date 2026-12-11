---------------------------- MODULE EngineGrantTrace ----------------------------
EXTENDS EngineGrant, EngineGrantTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "grant_check" -> GrantCheck
      [] r.op = "self_grant"  -> SelfGrant
      [] r.op = "tick"        -> Tick
      [] OTHER                -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ transport = r.transport
    /\ payloadActor = r.payloadActor
    /\ callerIsAdmin = r.callerIsAdmin
    /\ spoofAccepted = r.spoofAccepted
    /\ selfGrantWritten = r.selfGrantWritten
=============================================================================
