---------------------- MODULE EngineSessionLifeTrace ----------------------
(* Trace validation: a seeded walk over the real engine
   (app/tests/engine_session_life_walk.cpp) is a behaviour of
   EngineSessionLife.tla. Each record is what the engine holds once an act is
   done. In a record with `cut` the store failed at one of the act's writes,
   the server was opened again on what was durable, and the act done again:
   what is left must be what one uninterrupted act leaves, the turns the
   restart ended and the queues it drained apart. *)
EXTENDS EngineSessionLife, Sequences, EngineSessionLifeTraceData

VARIABLE i
traceVars == <<vars, i>>

Restarted(x) == [x EXCEPT !.turn = {}]
Act(r, x) ==
    CASE r.op = "make"  -> Fresh(x)
      [] r.op = "send"  -> Sent(x, r.id)
      [] r.op = "close" -> Closed(x, r.id)
      [] r.op = "load"  -> Loaded(x, r.id)
      [] OTHER          -> [x EXCEPT !.next = 0]
After(r) == IF r.cut THEN Drained(Act(r, Restarted(s))) ELSE Act(r, s)

Holds(x, r) ==
    /\ x.open = r.open /\ x.arch = r.arch /\ x.turn = r.turn /\ x.stopped = r.stopped
    /\ \A k \in Ids : x.q[k] = r.q[k] /\ x.said[k] = r.said[k]

\* The first record is the engine as it opened.
TraceInit == Init /\ Holds(s, Trace[1]) /\ i = 2
TraceNext ==
    \/ /\ i <= Len(Trace)
       /\ s' = After(Trace[i]) /\ Holds(s', Trace[i]) /\ i' = i + 1
       /\ UNCHANGED <<job, sent, typed, fresh, lasts, crashes>>
    \/ i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

TraceTypeOK == TypeOK
TraceAlwaysOne == AlwaysOne
TraceArchivedIsStill == ArchivedIsStill
=============================================================================
