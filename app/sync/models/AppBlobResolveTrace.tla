------------------------ MODULE AppBlobResolveTrace ------------------------
(* Trace validation of AppBlobResolve over the real ServerSync and WindowSync (app/sync/tests/blob_resolve_walk.cpp).
   The walk asks for blobs, answers its resolver's jobs, and after each step pumps both ends until the link is
   quiet; it then records the code's own state: what the window holds for each id (WindowSync get_blob and
   blob_refusal), what the server holds and awaits (ServerSync holds_blob and blob_awaited), the jobs open and
   how often ServerSync called the resolver. At a quiet link AppBlobResolve's steps fold into these:

     start  a fresh server and window: every id idle, nothing held, awaited or open;
     ask    the window asks for an id not shown: an awaited id waits for the same answer (no new call, no new
            job); any other is refused at once (one call) or gets a job (one call, one job, now awaited);
     job    an open job ends: its id is shown, with the file as it was then, or refused; either way no longer
            awaited, and nothing held;
     letgo  the window lets a shown id's bytes go: idle again, to be asked for again.

   Between steps the walk writes the files again (`file` counts how often); `have` is the one the window shows.

   Each record must follow its predecessor by its step, and keep AppBlobResolve's invariants at a quiet link:
   asked iff awaited iff one job open (AnswerOwed, AwaitedHasJob, OneJob), nothing held (NothingKept). *)
EXTENDS Sequences, Integers, FiniteSets, TLC, AppBlobResolveTraceData

VARIABLES cursor, ok

vars == <<cursor, ok>>

Ids == DOMAIN Trace[1].win

Quiet(r) ==
    /\ \A i \in Ids : r.win[i] \in {"idle", "asked", "shown", "refused"}
    /\ \A i \in Ids : (r.win[i] = "asked") <=> (i \in r.awaited)
    /\ \A i \in Ids : (i \in r.awaited) <=> (r.jobs[i] = 1)
    /\ \A i \in Ids : r.jobs[i] <= 1
    /\ r.held = {}

Fresh(r) ==
    /\ \A i \in Ids : r.win[i] = "idle" /\ r.jobs[i] = 0 /\ r.calls[i] = 0
    /\ r.held = {} /\ r.awaited = {}

Others(p, r, i) ==
    \A k \in Ids \ {i} : r.win[k] = p.win[k] /\ r.jobs[k] = p.jobs[k] /\ r.calls[k] = p.calls[k]

AskStep(p, r) ==
    LET i == r.id IN
    /\ p.win[i] /= "shown"
    /\ Others(p, r, i)
    /\ r.held = p.held
    /\ \/ /\ i \in p.awaited
          /\ r.win[i] = "asked" /\ r.awaited = p.awaited
          /\ r.jobs[i] = p.jobs[i] /\ r.calls[i] = p.calls[i]
       \/ /\ i \notin p.awaited
          /\ r.win[i] = "refused" /\ r.awaited = p.awaited
          /\ r.jobs[i] = p.jobs[i] /\ r.calls[i] = p.calls[i] + 1
       \/ /\ i \notin p.awaited
          /\ r.win[i] = "asked" /\ r.awaited = p.awaited \cup {i}
          /\ r.jobs[i] = p.jobs[i] + 1 /\ r.calls[i] = p.calls[i] + 1

JobStep(p, r) ==
    LET i == r.id IN
    /\ p.jobs[i] = 1 /\ r.jobs[i] = 0
    /\ i \in p.awaited /\ r.awaited = p.awaited \ {i}
    /\ r.calls[i] = p.calls[i]
    /\ \A k \in Ids \ {i} : r.win[k] = p.win[k] /\ r.jobs[k] = p.jobs[k] /\ r.calls[k] = p.calls[k]
    /\ IF r.outcome = "ok"
       THEN r.held = p.held /\ r.win[i] = "shown" /\ r.have[i] = r.file[i]
       ELSE r.held = p.held /\ r.win[i] = "refused"

LetGoStep(p, r) ==
    LET i == r.id IN
    /\ p.win[i] = "shown" /\ r.win[i] = "idle"
    /\ r.jobs = p.jobs /\ r.calls = p.calls /\ r.held = p.held /\ r.awaited = p.awaited
    /\ \A k \in Ids \ {i} : r.win[k] = p.win[k]

Step(p, r) ==
    CASE r.op = "start" -> Fresh(r)
      [] r.op = "ask" -> AskStep(p, r)
      [] r.op = "job" -> JobStep(p, r)
      [] r.op = "letgo" -> LetGoStep(p, r)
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
