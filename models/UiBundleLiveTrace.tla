------------------------- MODULE UiBundleLiveTrace --------------------------
\* live_policy_test.cpp feeds a never-shown overlay ready programs, then
\* reveals it. The model consumes only the stimulus and independently
\* predicts the live generation and the verdict written by that step.
EXTENDS UiBundleLive, UiBundleLiveTraceData, Sequences
VARIABLE i
traceVars == <<liveVars, i>>

TraceInit == LiveInit /\ i = 0

TraceNext ==
    IF i < Len(Trace)
    THEN /\ i' = i + 1
         /\ Step(Trace[i+1].event, Trace[i+1].kind)
    ELSE UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext]_traceVars

TraceMatches ==
    /\ Len(Trace) >= 3
    /\ i > 0 => (app.live = Trace[i].live /\ app.verdict = Trace[i].verdict)
=============================================================================
