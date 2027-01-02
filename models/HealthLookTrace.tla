-------------------------- MODULE HealthLookTrace --------------------------
\* A walk of the code (tests/model/health_look_walk.cpp, over src/server/ai_health.h Looks) replayed in HealthLook.tla:
\* each row's step taken by the model's action, and the code's state and answers after it matching the model's. A step
\* the model does not allow is replayed as no step, so what the code did differs and Matches fails.
EXTENDS HealthLook, HealthLookTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

Apply(t) == CASE t.op = "start" -> IF ENABLED Start(t.place) THEN Start(t.place) ELSE UNCHANGED vars
              [] t.op = "return" -> IF ENABLED Return(t.place) THEN Return(t.place) ELSE UNCHANGED vars
              [] t.op = "late" -> IF ENABLED Late(t.places) THEN Late(t.places) ELSE UNCHANGED vars
              [] t.op = "serve" -> Serve

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN row' = row + 1 /\ Apply(Trace[row + 1]) ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

Matches == LET r == Trace[row] IN
           /\ back = r.back
           /\ \A p \in Places : look[p] = r.look[p] /\ threads[p] = r.threads[p] /\ answer[p] = r.answer[p]
=============================================================================
