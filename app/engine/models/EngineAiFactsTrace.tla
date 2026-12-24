------------------------- MODULE EngineAiFactsTrace -------------------------
(* One walk of the real AiFacts (app/tests/engine_ai_facts_walk.cpp) replayed in EngineAiFacts.tla: each row's step
   taken by the model's action, and after it what the code's records say must be what the model shows. *)
EXTENDS EngineAiFacts, Sequences, EngineAiFactsTraceData

VARIABLE cursor
traceVars == <<vars, cursor>>

Step(r) ==
    CASE r.op = "answer" -> Answer(r.s)
      [] r.op = "refuse" -> Refuse(r.s)
      [] r.op = "lift" -> Lift(r.s)
      [] r.op = "lose" -> Lose(r.s)
      [] r.op = "open" -> Open(r.s)
      [] r.op = "signin" -> SignIn
      [] r.op = "start" -> Start(r.s)
      [] r.op = "reopen" -> Reopen
      [] OTHER -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

Matches ==
    /\ \A s \in Sessions : Trace[cursor].shown[s] = Shown(s)
    /\ Trace[cursor].needs = Refused
=============================================================================
