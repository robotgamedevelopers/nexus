----------------------- MODULE EngineFriendFactsTrace -----------------------
(* One walk of the real FriendFacts (app/tests/engine_friend_facts_walk.cpp) replayed in EngineFriendFacts.tla: each
   row's step taken by the model's action, and after it what a friend reads (stalled, the restarts) must be the
   model's. *)
EXTENDS EngineFriendFacts, Sequences, EngineFriendFactsTraceData

VARIABLE cursor
traceVars == <<vars, cursor>>

Step(r) ==
    CASE r.op = "open" -> Open
      [] r.op = "close" -> Close
      [] r.op = "say" -> Say
      [] r.op = "kids" -> Kids(r.n)
      [] r.op = "message" -> Message(TRUE)
      [] r.op = "untaken" -> Message(FALSE)
      [] r.op = "take" -> Take
      [] r.op = "crash" -> Ends(TRUE)
      [] r.op = "ended" -> Ends(FALSE)
      [] r.op = "start" -> Start
      [] r.op = "tick" -> Tick
      [] OTHER -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace) THEN cursor' = cursor + 1 /\ Step(Trace[cursor']) ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

Matches == LET r == Trace[cursor] IN
    /\ (turn \/ kids > 0) = r.working
    /\ Stalled = r.stalled
    /\ restarts = r.restarts
=============================================================================
