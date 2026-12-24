--------------------------- MODULE OutboundCallTrace ---------------------------
\* Trace check: outbound_walk drives the real HttpsClient (app/outbound/https_client.cpp) over a seeded fake TLS
\* backend and records, after every step, the op it was and the client's own state (CallState, from its observer). Each
\* record must be a step OutboundCall allows, and the state after it must be the model's (Matches).
EXTENDS OutboundCall, OutboundCallTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "begin"      -> Begin
      [] r.op = "dial"       -> Dial
      [] r.op = "handshake"  -> Handshake(r.pqOk)
      [] r.op = "lease"      -> Lease
      [] r.op = "send"       -> Send(r.sentAll)
      [] r.op = "read"       -> ReadTo(r.received)
      [] r.op = "finish"     -> Finish(r.outcome)
      [] r.op = "tick"       -> Tick
      [] r.op = "cancel_req" -> CancelRequest
      [] OTHER               -> FALSE

TraceInit == Init /\ cursor = 1

\* Stutters only at the end of the trace; a record the model does not allow is a deadlock (never run with -deadlock).
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
    /\ phase = r.phase
    /\ handshook = r.handshook
    /\ pqOk = r.pqOk
    /\ secretHeld = r.secretHeld
    /\ sentAny = r.sentAny
    /\ sentAll = r.sentAll
    /\ received = r.received
    /\ outcome = r.outcome
    /\ now = r.now
    /\ cancelReq = r.cancelReq
    /\ errorHasSecret = r.errorHasSecret
=============================================================================
