---------------------- MODULE EngineSessionLifeTrace ----------------------
(* Trace validation: a seeded walk over the real engine
   (app/tests/engine_session_life_walk.cpp) is a behaviour of
   EngineSessionLife.tla. Each record is what the engine holds once an act is
   done. In a record with `cut` the store failed at one of the act's writes,
   the server was opened again on what was durable, and the act done again:
   what is left must be what one uninterrupted act leaves, on sessions the
   restart cut. *)
EXTENDS EngineSessionLife, EngineSessionLifeTraceData

VARIABLE i
traceVars == <<vars, i>>

Act(r, x) ==
    CASE r.op = "make"  -> Made(x)
      [] r.op = "send"  -> Sent(x, r.id)
      [] r.op = "mail"  -> Mailed(x, r.id)
      [] r.op = "close" -> Closed(x, r.id)
      [] r.op = "load"  -> Loaded(x, r.id)
      [] OTHER          -> [x EXCEPT !.next = 0]

\* Mail a close hands on may open a turn before the cut, which then ends it, or after: `sent` tells the two apart.
After(r) ==
    IF ~r.cut THEN {Act(r, s)}
    ELSE {Act(r, Restarted(s)), Restarted(Act(r, s))}

Holds(x, r) ==
    /\ x.open = r.open /\ x.arch = r.arch /\ x.listed = r.listed /\ x.turn = r.turn /\ x.down = r.down
    /\ x.stopped = r.stopped
    /\ \A k \in Ids : x.q[k] = r.q[k] /\ x.said[k] = r.said[k]

\* The first record is the engine as it opened.
TraceInit == Init /\ Holds(s, Trace[1]) /\ i = 2
TraceNext ==
    \/ /\ i <= Len(Trace)
       /\ s' \in After(Trace[i]) /\ Holds(s', Trace[i]) /\ i' = i + 1
       /\ UNCHANGED <<job, typed, mail, fresh, opens, lasts, crashes>>
    \/ i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

TraceTypeOK == TypeOK
TraceAlwaysOne == AlwaysOne
TraceArchivedIsStill == ArchivedIsStill
TraceShownIsOpen == s.listed = s.open
=============================================================================
