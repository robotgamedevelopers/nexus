--------------------------- MODULE AppUploadTrace ---------------------------
(* Trace validation of AppUpload over the real ServerSync and WindowSync (app/sync/tests/upload_walk.cpp). The walk
   sends uploads of zero, one, one and a half and two chunks, ends its receiver's jobs, drops the link, and after
   each step pumps both ends until the link is quiet; it then records the code's own state: each upload's answer as
   the window holds it (WindowSync upload_answer, uploads_unanswered), what the server owes and has arriving
   (ServerSync upload_awaited, uploads_arriving), the jobs open, how often the receiver was called and whether it got
   the bytes whole. At a quiet link AppUpload's steps fold into these:

     start  a fresh server and window: no upload, nothing owed, arriving or open;
     send   the window sends an upload: every chunk goes, one at a time, and the receiver gets it whole once; it
            refuses at once (refused, no job) or takes it (sending, owed, one job);
     job    an open job ends while its answer is owed: placed or refused, no longer owed;
     stale  an open job ends after its link ended: nothing changes but the job;
     drop   the link ends: every upload sending is lost, nothing is owed, the jobs stay open.

   Each record must follow its predecessor by its step, and keep AppUpload's invariants at a quiet link: nothing
   arriving, sending iff owed (AnswerOwed), owed only with a job (AwaitedHasJob), one receiver call per upload
   (OneAnswer's server half), placed only when whole (PlacedIsWhole). *)
EXTENDS Sequences, Integers, FiniteSets, TLC, AppUploadTraceData

VARIABLES cursor, ok

vars == <<cursor, ok>>

Ids == DOMAIN Trace[1].win

Sending(r) == {i \in Ids : r.win[i] = "sending"}

Quiet(r) ==
    /\ r.arriving = 0
    /\ \A i \in Ids : r.win[i] \in {"none", "sending", "placed", "refused", "lost"}
    /\ \A i \in Ids : (r.win[i] = "sending") <=> (i \in r.awaited)
    /\ \A i \in Ids : i \in r.awaited => r.jobs[i] >= 1
    /\ \A i \in Ids : r.calls[i] <= 1 /\ r.jobs[i] <= 1
    /\ \A i \in Ids : r.win[i] = "placed" => r.whole[i]
    /\ r.unanswered = Cardinality(Sending(r))

Fresh(r) ==
    /\ \A i \in Ids : r.win[i] = "none" /\ r.jobs[i] = 0 /\ r.calls[i] = 0
    /\ r.awaited = {} /\ r.arriving = 0 /\ r.unanswered = 0

Others(p, r, i) ==
    \A k \in Ids \ {i} : r.win[k] = p.win[k] /\ r.jobs[k] = p.jobs[k] /\ r.calls[k] = p.calls[k]

SendStep(p, r) ==
    LET i == r.id IN
    /\ p.win[i] = "none"
    /\ Others(p, r, i)
    /\ r.calls[i] = p.calls[i] + 1 /\ r.whole[i]
    /\ \/ /\ r.win[i] = "refused" /\ r.awaited = p.awaited /\ r.jobs[i] = p.jobs[i]
       \/ /\ r.win[i] = "sending" /\ r.awaited = p.awaited \cup {i} /\ r.jobs[i] = p.jobs[i] + 1

JobStep(p, r) ==
    LET i == r.id IN
    /\ i \in p.awaited /\ r.awaited = p.awaited \ {i}
    /\ p.jobs[i] = 1 /\ r.jobs[i] = 0 /\ r.calls[i] = p.calls[i]
    /\ Others(p, r, i)
    /\ r.win[i] = IF r.outcome = "ok" THEN "placed" ELSE "refused"

StaleStep(p, r) ==
    LET i == r.id IN
    /\ i \notin p.awaited /\ r.awaited = p.awaited
    /\ p.jobs[i] = 1 /\ r.jobs[i] = 0 /\ r.calls[i] = p.calls[i]
    /\ r.win[i] = p.win[i]
    /\ Others(p, r, i)

DropStep(p, r) ==
    /\ r.awaited = {}
    /\ \A i \in Ids : r.jobs[i] = p.jobs[i] /\ r.calls[i] = p.calls[i]
    /\ \A i \in Ids : r.win[i] = IF p.win[i] = "sending" THEN "lost" ELSE p.win[i]

Step(p, r) ==
    CASE r.op = "start" -> Fresh(r)
      [] r.op = "send" -> SendStep(p, r)
      [] r.op = "job" -> JobStep(p, r)
      [] r.op = "stale" -> StaleStep(p, r)
      [] r.op = "drop" -> DropStep(p, r)
      [] OTHER -> FALSE

Init ==
    /\ cursor = 1
    /\ ok = (Trace[1].op = "start" /\ Fresh(Trace[1]) /\ Quiet(Trace[1]))

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ ok' = (ok /\ Step(Trace[cursor], Trace[cursor + 1]) /\ Quiet(Trace[cursor + 1]))
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches == ok
=============================================================================
