-------------------------- MODULE CodexGoalDriverTrace --------------------------
EXTENDS CodexGoalDriver, CodexGoalDriverTraceData

VARIABLE i
allVars == <<i, vars>>
TraceInit == Init /\ i = 0
TraceNext == IF i < Len(Trace) THEN
                 /\ i' = i + 1
                 /\ Step(Trace[i'].op, Trace[i'].value)
             ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

TraceMatches == i > 0 =>
    LET r == Trace[i] IN
    /\ r.native = native /\ r.pending = pending /\ r.shown = shown /\ r.sent = sent
    /\ r.inFlight = IF pending = <<>> THEN 0 ELSE 1
=============================================================================
