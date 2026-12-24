------------------------- MODULE AppAiReadinessTrace -------------------------
\* A walk of the code (app/sync/tests/ai_readiness_walk.cpp, over app/sync/ai_readiness.h) replayed in AppAiReadiness.tla:
\* each row's step taken by the model's action, and the book's state after it matching the model's. A step the model
\* does not allow is replayed as no step, so the code's state after it differs and Matches fails.
EXTENDS AppAiReadiness, AppAiReadinessTraceData
VARIABLE row
traceVars == <<vars, row>>

Apply(t) == CASE t.op = "add" -> IF ENABLED Add(t.ai, t.facts, FALSE) THEN Add(t.ai, t.facts, FALSE) ELSE UNCHANGED vars
              [] t.op = "remove" -> IF ENABLED Remove(t.ai) THEN Remove(t.ai) ELSE UNCHANGED vars
              [] t.op = "change" -> IF ENABLED Change(t.ai, t.facts) THEN Change(t.ai, t.facts) ELSE UNCHANGED vars
              [] t.op = "drift" -> IF ENABLED Drift(t.ai, t.facts) THEN Drift(t.ai, t.facts) ELSE UNCHANGED vars
              [] t.op = "start" -> IF ENABLED Start(t.ai) THEN Start(t.ai) ELSE UNCHANGED vars
              [] t.op = "finish" -> IF ENABLED Finish(t.ai) THEN Finish(t.ai) ELSE UNCHANGED vars
              [] t.op = "tick" -> IF ENABLED Tick(t.ais) THEN Tick(t.ais) ELSE UNCHANGED vars
              [] t.op = "prompt" -> IF ENABLED Prompt(t.ai) THEN Prompt(t.ai) ELSE UNCHANGED vars

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Apply(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

Matches == LET r == Trace[row] IN
           \A a \in AIs : /\ present[a] = r.present[a]
                          /\ shown[a] = r.shown[a]
                          /\ judged[a] = r.judged[a]
                          /\ running[a] = r.running[a]
                          /\ wanted[a] = r.wanted[a]
                          /\ reason[a] = r.reason[a]
                          /\ present[a] => gen[a] = r.gen[a]
                          /\ deepWanted[a] = r.deep[a]
                          /\ present[a] => reached[a] = r.reached[a]
=============================================================================
