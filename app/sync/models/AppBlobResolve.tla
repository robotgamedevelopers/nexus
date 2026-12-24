--------------------------- MODULE AppBlobResolve ---------------------------
(* A window's blob request the server does not hold (app/sync/server_sync.cpp handle_blob_request, put_blob,
   refuse_blob; app/sync/window_sync.cpp request_blob, handle_blob_chunk, handle_blob_refused), with the
   engine's resolver (app/engine/reply_image_engine.cpp) as the one who answers: at once with a refusal, or
   later, from an async job, with the bytes (put_blob) or a refusal (refuse_blob).

   One link, FIFO each way (sync.blob). The window may ask for an id again at any time but once its bytes
   are shown (WindowSync::request_blob clears an old refusal). The bound is the asks per id.

   Properties:
     AnswerOwed  a window waiting on an id always has its answer on the way: its request unread, the
                 resolver's job owed, or the answer in the channel toward it (nothing waits for ever);
     OneJob      at most one job per id: a request for an awaited id waits for the same answer;
     ShownIsHeld the window shows only bytes the server holds (it put them);
     AwaitedHasJob an awaited id has its job.

   Bug selects a broken variant the witnesses must refuse:
     "resolve_twice"   a request for an awaited id calls the resolver again (OneJob);
     "silent_refusal"  refuse_blob forgets the id but sends nothing (AnswerOwed). *)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS Ids, MaxAsks, Bug

VARIABLES win, toServer, toWindow, held, awaited, jobs, asks

vars == <<win, toServer, toWindow, held, awaited, jobs, asks>>

WinStates == {"idle", "asked", "shown", "refused"}
Outcomes == {"ok", "no"}

TypeOK ==
    /\ win \in [Ids -> WinStates]
    /\ toServer \in Seq(Ids)
    /\ toWindow \in Seq([id: Ids, kind: {"bytes", "refused"}])
    /\ held \subseteq Ids
    /\ awaited \subseteq Ids
    /\ jobs \in SUBSET [id: Ids, outcome: Outcomes, n: 1..(MaxAsks + 1)]
    /\ asks \in [Ids -> 0..MaxAsks]

Init ==
    /\ win = [i \in Ids |-> "idle"]
    /\ toServer = <<>>
    /\ toWindow = <<>>
    /\ held = {}
    /\ awaited = {}
    /\ jobs = {}
    /\ asks = [i \in Ids |-> 0]

\* WindowSync::request_blob: any id not shown, again if it likes; an old refusal is cleared.
WindowAsk(i) ==
    /\ win[i] /= "shown"
    /\ asks[i] < MaxAsks
    /\ win' = [win EXCEPT ![i] = "asked"]
    /\ toServer' = Append(toServer, i)
    /\ asks' = [asks EXCEPT ![i] = @ + 1]
    /\ UNCHANGED <<toWindow, held, awaited, jobs>>

JobsFor(i) == {j \in jobs : j.id = i}

\* ServerSync::handle_blob_request, with the resolver's choice.
ServerRead ==
    /\ toServer /= <<>>
    /\ LET i == Head(toServer) IN
       /\ toServer' = Tail(toServer)
       /\ UNCHANGED <<win, asks>>
       /\ IF i \in held
          THEN /\ toWindow' = Append(toWindow, [id |-> i, kind |-> "bytes"])
               /\ UNCHANGED <<held, awaited, jobs>>
          ELSE IF i \in awaited /\ Bug /= "resolve_twice"
          THEN UNCHANGED <<toWindow, held, awaited, jobs>>
          ELSE \/ \* the resolver refuses at once
                  /\ toWindow' = Append(toWindow, [id |-> i, kind |-> "refused"])
                  /\ UNCHANGED <<held, awaited, jobs>>
               \/ \* the resolver starts a job and answers later
                  /\ \E o \in Outcomes :
                       jobs' = jobs \cup {[id |-> i, outcome |-> o, n |-> Cardinality(JobsFor(i)) + 1]}
                  /\ awaited' = awaited \cup {i}
                  /\ UNCHANGED <<toWindow, held>>

\* A job ends on the engine's loop: put_blob or refuse_blob.
JobEnd(j) ==
    /\ j \in jobs
    /\ jobs' = jobs \ {j}
    /\ UNCHANGED <<win, toServer, asks>>
    /\ IF j.outcome = "ok"
       THEN /\ held' = held \cup {j.id}
            /\ awaited' = awaited \ {j.id}
            /\ toWindow' = Append(toWindow, [id |-> j.id, kind |-> "bytes"])
       ELSE /\ UNCHANGED held
            /\ IF j.id \in awaited
               THEN /\ awaited' = awaited \ {j.id}
                    /\ toWindow' = IF Bug = "silent_refusal" THEN toWindow
                                   ELSE Append(toWindow, [id |-> j.id, kind |-> "refused"])
               ELSE UNCHANGED <<awaited, toWindow>>

\* WindowSync reads sync.blob: bytes are shown; a refusal is kept (never over bytes already shown).
WindowRead ==
    /\ toWindow /= <<>>
    /\ LET m == Head(toWindow) IN
       /\ toWindow' = Tail(toWindow)
       /\ win' = IF m.kind = "bytes" THEN [win EXCEPT ![m.id] = "shown"]
                 ELSE IF win[m.id] = "shown" THEN win
                 ELSE [win EXCEPT ![m.id] = "refused"]
       /\ UNCHANGED <<toServer, held, awaited, jobs, asks>>

Next ==
    \/ \E i \in Ids : WindowAsk(i)
    \/ ServerRead
    \/ \E j \in jobs : JobEnd(j)
    \/ WindowRead

\* The bounded behaviours end (every ask answered): checked with -deadlock.
Spec == Init /\ [][Next]_vars

AnswerOwed ==
    \A i \in Ids :
        win[i] = "asked" =>
            \/ \E k \in 1..Len(toServer) : toServer[k] = i
            \/ i \in awaited
            \/ \E k \in 1..Len(toWindow) : toWindow[k].id = i

OneJob == \A i \in Ids : Cardinality(JobsFor(i)) <= 1

ShownIsHeld == \A i \in Ids : win[i] = "shown" => i \in held

AwaitedHasJob == \A i \in awaited : JobsFor(i) /= {}

=============================================================================
