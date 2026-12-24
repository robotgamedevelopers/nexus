--------------------- MODULE EngineAttentionFactsTrace ---------------------
(* One walk of the real AttentionFacts over a store in memory (app/tests/engine_attention_facts_walk.cpp) replayed in
   EngineAttentionFacts.tla: each row's step taken by the model's action, and after it the desk and the store's records
   must be the model's. *)
EXTENDS EngineAttentionFacts, Sequences, EngineAttentionFactsTraceData

VARIABLE cursor
traceVars == <<vars, cursor>>

Step(r) ==
    CASE r.op = "busy" -> Busy(r.s)
      [] r.op = "end" -> End(r.s, r.asks)
      [] r.op = "down" -> Down(r.s, r.asks)
      [] r.op = "view" -> View(r.w, r.s)
      [] r.op = "linkend" -> LinkEnd
      [] r.op = "broken" -> SetBroken(r.asks)
      [] r.op = "flush" -> Flush
      [] OTHER -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

Matches == LET r == Trace[cursor] IN
    /\ mark = r.mark
    /\ viewer = r.viewer
    /\ markStored = r.markStored
    /\ viewStored = r.viewStored
=============================================================================
