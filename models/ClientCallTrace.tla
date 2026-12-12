--------------------------- MODULE ClientCallTrace ---------------------------
\* tests/server/client_call_walk.cpp drives the production relay and both
\* ClientCalls receivers. The post-state is what publishUi actually exposed.
\* No preference file is written. A promise supplies each worker's answer.
EXTENDS Naturals, Sequences, ClientCallTraceData

VARIABLES last, owner, pending, seen, expired, returned, twice, wrong, k
M == INSTANCE ClientCall
state == <<last, owner, pending, seen, expired, returned, twice, wrong>>
allVars == <<last, owner, pending, seen, expired, returned, twice, wrong, k>>

Outputs(r, startId, replyId, finishId, failed) ==
    /\ r.started = startId /\ r.replied = replyId
    /\ r.finished = finishId /\ r.error = failed

Silent(r) == Outputs(r, 0, 0, 0, FALSE)

Observe(r) ==
    LET w == r.win
        id == pending[w]
    IN CASE r.op = "issue" ->
               /\ r.id = last + 1 /\ Silent(r)
               /\ M!Issue(w, w)
         [] r.op = "poll" ->
               IF id # 0 /\ id \notin seen
               THEN M!Start(w, FALSE) /\ Outputs(r, id, 0, 0, FALSE)
               ELSE UNCHANGED state /\ Silent(r)
         [] r.op = "complete" ->
               /\ UNCHANGED state
               /\ Outputs(r, 0, id, 0, FALSE)
         [] r.op = "receive" ->
               IF id # 0 /\ r.id = id
               THEN M!Accept(w, w, r.id, FALSE, FALSE) /\ Outputs(r, 0, 0, id, FALSE)
               ELSE UNCHANGED state /\ Silent(r)
         [] r.op = "early" -> UNCHANGED state /\ Silent(r)
         [] r.op \in {"timeout", "disconnect"} ->
               M!Withdraw(w) /\ Outputs(r, 0, 0, id, TRUE)
         [] OTHER -> FALSE

TraceInit == M!Init /\ k = 0
Advance ==
    /\ k < Len(Trace)
    /\ k' = k + 1
    /\ Observe(Trace[k+1])
    /\ pending'["a"] = Trace[k+1].a
    /\ pending'["b"] = Trace[k+1].b

\* A missing event must not look like a completed trace.
Done == k = Len(Trace) /\ k = 17 /\ UNCHANGED allVars
TraceSpec == TraceInit /\ [][Advance \/ Done]_allVars
Sound == M!OnlyOrigin /\ M!Once /\ M!MatchingReply
=============================================================================
