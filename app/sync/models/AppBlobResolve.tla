--------------------------- MODULE AppBlobResolve ---------------------------
(* A window's blob request the server does not hold (app/sync/server_sync.cpp handle_blob_request, answer_blob,
   refuse_blob; app/sync/window_sync.cpp request_blob, take_blob, handle_blob_chunk, handle_blob_refused), with the
   engine's resolver (app/engine/reply_image_engine.cpp) as the one who answers: at once with a refusal, or
   later, from an async job, with the file's bytes as they are then (answer_blob) or a refusal (refuse_blob).
   The AI may write the file again at any time, and the window may let the bytes go and ask again.

   One link, FIFO each way (sync.blob). The window may ask for an id again at any time but while its bytes
   are shown (WindowSync::request_blob clears an old refusal), and while one ask is out only if AskTwice: the
   window's image cache never does. The bounds are the asks and the writes per id.

   Properties:
     AnswerOwed  a window waiting on an id always has its answer on the way: its request unread, the
                 resolver's job owed, or the answer in the channel toward it (nothing waits for ever);
     OneJob      at most one job per id: a request for an awaited id waits for the same answer;
     NothingKept the server keeps no bytes it answered with: what was shown is not memory for the link's life;
     Fresh       with one ask out at a time, the bytes shown are the file's as it was when they were asked for,
                 or newer: a file written again shows its new picture on the next ask;
     AwaitedHasJob an awaited id has its job.

   Bug selects a broken variant the witnesses must refuse:
     "resolve_twice"   a request for an awaited id calls the resolver again (OneJob);
     "silent_refusal"  refuse_blob forgets the id but sends nothing (AnswerOwed);
     "keep"            the server holds what it answered and answers the next ask from it (NothingKept, Fresh). *)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS Ids, MaxAsks, MaxWrites, AskTwice, Bug

VARIABLES win, toServer, toWindow, held, awaited, jobs, asks,
          file,     \* each id's file: how often it was written
          want,     \* what the file was at the window's last ask
          have      \* what was read for the bytes the window shows

files == <<file, want, have>>
vars == <<win, toServer, toWindow, held, awaited, jobs, asks, files>>

Kept == {b.id : b \in held}

WinStates == {"idle", "asked", "shown", "refused"}
Outcomes == {"ok", "no"}

TypeOK ==
    /\ win \in [Ids -> WinStates]
    /\ toServer \in Seq(Ids)
    /\ toWindow \in Seq([id: Ids, kind: {"bytes", "refused"}, of: 0..MaxWrites])
    /\ held \subseteq [id: Ids, of: 0..MaxWrites]
    /\ \A f \in {file, want, have} : f \in [Ids -> 0..MaxWrites]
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
    /\ file = [i \in Ids |-> 0] /\ want = [i \in Ids |-> 0] /\ have = [i \in Ids |-> 0]

\* The AI writes the file again.
Write(i) ==
    /\ file[i] < MaxWrites
    /\ file' = [file EXCEPT ![i] = @ + 1]
    /\ UNCHANGED <<win, toServer, toWindow, held, awaited, jobs, asks, want, have>>

\* WindowSync::take_blob, and the cache lets the picture go: out of sight, and too much is held.
WindowLetGo(i) ==
    /\ win[i] = "shown"
    /\ win' = [win EXCEPT ![i] = "idle"]
    /\ UNCHANGED <<toServer, toWindow, held, awaited, jobs, asks, files>>

\* WindowSync::request_blob: any id not shown; an old refusal is cleared.
WindowAsk(i) ==
    /\ win[i] /= "shown"
    /\ AskTwice \/ win[i] /= "asked"
    /\ asks[i] < MaxAsks
    /\ win' = [win EXCEPT ![i] = "asked"]
    /\ toServer' = Append(toServer, i)
    /\ asks' = [asks EXCEPT ![i] = @ + 1]
    /\ want' = [want EXCEPT ![i] = file[i]]
    /\ UNCHANGED <<toWindow, held, awaited, jobs, file, have>>

JobsFor(i) == {j \in jobs : j.id = i}

\* ServerSync::handle_blob_request, with the resolver's choice.
ServerRead ==
    /\ toServer /= <<>>
    /\ LET i == Head(toServer) IN
       /\ toServer' = Tail(toServer)
       /\ UNCHANGED <<win, asks, files>>
       /\ IF i \in Kept
          THEN /\ toWindow' = Append(toWindow, [id |-> i, kind |-> "bytes",
                                                of |-> (CHOOSE b \in held : b.id = i).of])
               /\ UNCHANGED <<held, awaited, jobs>>
          ELSE IF i \in awaited /\ Bug /= "resolve_twice"
          THEN UNCHANGED <<toWindow, held, awaited, jobs>>
          ELSE \/ \* the resolver refuses at once
                  /\ toWindow' = Append(toWindow, [id |-> i, kind |-> "refused", of |-> 0])
                  /\ UNCHANGED <<held, awaited, jobs>>
               \/ \* the resolver starts a job and answers later
                  /\ \E o \in Outcomes :
                       jobs' = jobs \cup {[id |-> i, outcome |-> o, n |-> Cardinality(JobsFor(i)) + 1]}
                  /\ awaited' = awaited \cup {i}
                  /\ UNCHANGED <<toWindow, held>>

\* A job reads the file and ends on the engine's loop: answer_blob or refuse_blob.
JobEnd(j) ==
    /\ j \in jobs
    /\ jobs' = jobs \ {j}
    /\ UNCHANGED <<win, toServer, asks, files>>
    /\ IF j.outcome = "ok"
       THEN /\ held' = IF Bug = "keep" THEN held \cup {[id |-> j.id, of |-> file[j.id]]} ELSE held
            /\ awaited' = awaited \ {j.id}
            /\ toWindow' = IF j.id \in awaited
                            THEN Append(toWindow, [id |-> j.id, kind |-> "bytes", of |-> file[j.id]]) ELSE toWindow
       ELSE /\ UNCHANGED held
            /\ IF j.id \in awaited
               THEN /\ awaited' = awaited \ {j.id}
                    /\ toWindow' = IF Bug = "silent_refusal" THEN toWindow
                                   ELSE Append(toWindow, [id |-> j.id, kind |-> "refused", of |-> 0])
               ELSE UNCHANGED <<awaited, toWindow>>

\* WindowSync reads sync.blob: bytes are shown; a refusal is kept (never over bytes already shown).
WindowRead ==
    /\ toWindow /= <<>>
    /\ LET m == Head(toWindow) IN
       /\ toWindow' = Tail(toWindow)
       /\ win' = IF m.kind = "bytes" THEN [win EXCEPT ![m.id] = "shown"]
                 ELSE IF win[m.id] = "shown" THEN win
                 ELSE [win EXCEPT ![m.id] = "refused"]
       /\ have' = IF m.kind = "bytes" THEN [have EXCEPT ![m.id] = m.of] ELSE have
       /\ UNCHANGED <<toServer, held, awaited, jobs, asks, file, want>>

Next ==
    \/ \E i \in Ids : WindowAsk(i) \/ WindowLetGo(i) \/ Write(i)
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

NothingKept == held = {}

Fresh == \A i \in Ids : win[i] = "shown" => have[i] >= want[i]

AwaitedHasJob == \A i \in awaited : JobsFor(i) /= {}

=============================================================================
