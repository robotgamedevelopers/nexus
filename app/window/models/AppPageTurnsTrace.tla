------------------------- MODULE AppPageTurnsTrace -------------------------
(* The real PageTurns' own steps (app/window/tests/page_turns_walk.cpp): what was done, and every field after it.       *)
EXTENDS AppPageTurns, Sequences, AppPageTurnsTraceData

VARIABLE at
tvars == <<posted, taken, done, navigated, stop, ending, running, half, at>>

Step(r) == /\ CASE r.op = "post" -> Post(r.nav)
                [] r.op = "take" -> Take(r.kind)
                [] r.op = "finish" -> Finish
                [] r.op = "end" -> End
           /\ posted' = r.posted /\ taken' = r.taken /\ done' = r.done /\ navigated' = r.navigated
           /\ stop' = r.stop /\ ending' = r.ending /\ r.current = (done' >= navigated')
TraceInit == Init /\ at = 0
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ Step(Trace[at + 1])
TraceSpec == TraceInit /\ [][TraceNext]_tvars
Matches == at < Len(Trace) => ENABLED TraceNext
=============================================================================
