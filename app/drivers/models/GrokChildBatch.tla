---------------------------- MODULE GrokChildBatch ----------------------------
\* The Grok child batch: the flat batches of nexus-worker child sessions a Grok AI runs with nexus_child_batch
\* (app/drivers/grok_batch.h: GrokBatchState, the pure state machine, and GrokBatchRunner, which runs one child
\* process per task the state starts). Ported from v1's models/GrokChildBatch.tla (main, 1.0.73), whose module this is
\* unchanged but for the code it names: v1's drivers/rpc/nexus_rpc/grok_batch.py there, its C++ port here.
\*
\* The AI submits tasks (Submit, one task a batch here; the code admits any number, each judged alone): each is accepted
\* to the queue, or refused with its reason (SubmitBad: an entry with no prompt); an id given again (SubmitAgain) is
\* refused as a duplicate while the ledger holds it. The queue is first in, first out, and every change that frees a
\* slot refills it up to the capacity (GrokBatchState.refill: Fill below), unless the batch is stopped. A started task
\* has a child process (procs): it may wait on a tool (Wait, Run), finish with its result (Finish), or be refused by
\* the harness (Refuse: it failed, or the harness refused its session/new). The AI may cancel a task (Cancel). When
\* the turn's host ends (driver.Turn.run's finally with no host kept, or Turn.release of a kept one) the children
\* end with it: a /stop or the driver stopping latches refill off (End "stop"), and a turn ending in an error or the
\* host ending otherwise does not (End "clear"); a conversation change cancels as "cleared". Each task so ended is
\* told the real cause: `cause` is what happened, `why` the reason the code writes, and ReasonIsCause holds them equal.
\*
\* The ledger. The runner's state is in the driver process's memory, and the driver can die at any point (Crash: the
\* server restarts it after a crash, #2048): its memory is gone, and its children are told nothing; a child process
\* may outlive it (it is started in a group of its own, start_new_session, and only its stdin closes). So every change
\* is written at once to the conversation's ledger (disk: grok_batch.save_ledger, a 0600 file renamed into place;
\* the write is in the same step as the change because nothing the AI or a child can see happens between them in the
\* code: GrokBatchRunner::notify saves in the same call as the change it follows, with nothing between). The next driver (Boot) reads
\* it (attach_ledger, restore): finished, refused and cancelled tasks keep their state and reason, and a task that was
\* queued or running is cancelled as lost, with that reason; any child the old driver left running is ended
\* (end_orphaned_workers, the runner's Sweep); the batch sequence goes on from the ledger's. Read is the AI's status, results or wait.
\*
\* Reversed witnesses (models/witnesses): WGrokBatchRestartWipes, the driver before the ledger, whose restart kept
\* nothing (BootWith(FALSE, TRUE)): NoSilentLoss; WGrokBatchMalformedSession, the child session/new of 2026-12-14
\* whose McpServer entry did not match the shape the harness takes (the parent's), so the harness refused every child:
\* WorkersCanRun; WGrokBatchNoSweep, a restore that leaves the old driver's children running: NoOrphanChild;
\* WGrokBatchClearedReason, the driver before turn_end, which told the children of a turn ended in an error
\* "conversation cleared": ReasonIsCause; WGrokBatchFinishAnyStop, the runner before 2026-12-17, which took a child's
\* text as its result whatever ended its turn, so a turn Grok cancelled over one refused call was "finished" with only
\* the child's opening plan in it: FinishedOnlyOnEndTurn.
\*
\* A child's turn ends (ChildEnd) with Grok's stopReason: end_turn, Grok ended it itself, is the task's result
\* (Finish); any other (cancelled: Grok 1.0.88 cancels a child's whole turn over one call the driver refused it)
\* refuses the task, its reason "stopped" (stopped_reason in app/drivers/grok_batch.h; v1 a82f511e5).
\*
\* #2048 itself (v1's runner kept on args.grok_batch copied over the Turn.grok_batch method, fixed by TURN_ARGS) is not
\* modelled: it was Python attribute lookup, with no counterpart in the C++ port. Its consequence is: the driver
\* restart it led to (Crash, Boot).
\*
\* Bound to the code by app/drivers/tests/grok_batch_walk.cpp (GrokChildBatchTrace.tla). The reversed witnesses are
\* configurations of this module (models/witnesses/WGrokBatch*.cfg); WGrokBatchMalformedSession is Spec with
\* ChildShape # ParentShape.
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Tasks,          \* the task ids the AI may give
    Cap,            \* the batch's capacity (GrokBatchState.effective_capacity: its limit, nothing native running)
    MaxSubmits,     \* bounds the state space: submits in all
    MaxRestarts,    \* bounds the state space: driver crashes in all
    ParentShape,    \* the session/new shape the parent's session runs with, which the harness takes
    ChildShape      \* the shape the driver gives each child's session/new

ASSUME Cap \in Nat \ {0} /\ MaxSubmits \in Nat /\ MaxRestarts \in Nat

States == {"none", "queued", "working", "waiting", "finished", "refused", "cancelled"}
Live == {"queued", "working", "waiting"}
ActiveStates == {"working", "waiting"}
Terminal == {"finished", "refused", "cancelled"}
\* why and cause: "" for none; invalid (submit refused), failed or params (the harness refused the child), user (the
\* AI's cancel), stop (/stop), driver (the driver stopping), error (the turn ended in an error), host (the host ended
\* otherwise), cleared (the conversation changed), lost (a driver restart found it queued or running), stopped (its
\* child's turn ended other than end_turn)
Reasons == {"", "invalid", "failed", "params", "user", "stop", "driver", "error", "host", "cleared", "lost", "stopped"}
\* How a child's turn ended (session/prompt's stopReason), "" before it ended
Stops == {"", "end_turn", "cancelled"}

VARIABLES
    up,         \* the driver process runs
    mem,        \* the runner's state of each task (GrokBatchState.tasks), "none" when it has none
    why,        \* the reason it gives each task
    cause,      \* what ended each task (history: what the reason must say)
    queue,      \* the queued tasks, first in first out (GrokBatchState.queue)
    stopped,    \* refill latched off (GrokBatchState.stopped)
    seq,        \* the batch sequence (GrokBatchState::batch_seq_)
    issued,     \* every batch id given so far (history)
    reused,     \* an id, batch or task, was given twice (history)
    procs,      \* the tasks whose child process runs
    disk,       \* the conversation's ledger: what the next driver reads
    submitted,  \* the tasks the AI was told were accepted or refused (history)
    read,       \* the states the AI last read (status, results, wait)
    readOf,     \* the tasks it had submitted when it read
    subs,       \* submits so far
    restarts,   \* crashes so far
    ended       \* how each task's child's last turn ended (history)

vars == <<up, mem, why, cause, queue, stopped, seq, issued, reused, procs, disk, submitted, read, readOf, subs,
          restarts, ended>>

None == [t \in Tasks |-> "none"]
NoWhy == [t \in Tasks |-> ""]
Active(m) == {t \in Tasks : m[t] \in ActiveStates}
Snap(m, w, c, s, st) == [mem |-> m, why |-> w, cause |-> c, seq |-> s, stopped |-> st]
Empty == Snap(None, NoWhy, NoWhy, 0, FALSE)

\* GrokBatchState.refill: the queue's head starts while fewer than Cap run.
RECURSIVE FillQ(_, _, _)
FillQ(m, q, n) == IF q = <<>> \/ n >= Cap THEN [m |-> m, q |-> q]
                  ELSE FillQ([m EXCEPT ![Head(q)] = "working"], Tail(q), n + 1)
Fill(m, q, st) == IF st THEN [m |-> m, q |-> q] ELSE FillQ(m, q, Cardinality(Active(m)))

Init ==
    /\ up = TRUE
    /\ mem = None /\ why = NoWhy /\ cause = NoWhy /\ queue = <<>> /\ stopped = FALSE
    /\ seq = 0 /\ issued = {} /\ reused = FALSE
    /\ procs = {}
    /\ disk = Empty
    /\ submitted = {} /\ read = None /\ readOf = {}
    /\ subs = 0 /\ restarts = 0
    /\ ended = [t \in Tasks |-> ""]

\* A change of the running driver: the new task states m (a refill follows, f), reasons w and causes c, the queue q
\* and the latch st; the children that started now begin, the ended ones end; the ledger is written with it.
Change(m, w, c, q, st, s) ==
    LET f == Fill(m, q, st) IN
    /\ mem' = f.m /\ queue' = f.q /\ why' = w /\ cause' = c /\ stopped' = st
    /\ procs' = (procs \cap Active(f.m)) \cup (Active(f.m) \ Active(mem))
    /\ disk' = Snap(f.m, w, c, s, st)

\* submit: a new batch id; a fresh latch (a submit clears /stop's)
\* (again: a task id given a second time)
Batch(again) ==
    /\ subs < MaxSubmits
    /\ seq' = seq + 1 /\ issued' = issued \cup {seq + 1} /\ reused' = (reused \/ seq + 1 \in issued \/ again)
    /\ subs' = subs + 1

Submit(t) ==
    /\ up /\ t \notin submitted /\ Batch(FALSE)
    /\ Change([mem EXCEPT ![t] = "queued"], why, cause, Append(queue, t), FALSE, seq + 1)
    /\ submitted' = submitted \cup {t}
    /\ UNCHANGED <<up, read, readOf, restarts, ended>>

SubmitBad(t) ==
    /\ up /\ t \notin submitted /\ Batch(FALSE)
    /\ Change([mem EXCEPT ![t] = "refused"], [why EXCEPT ![t] = "invalid"], [cause EXCEPT ![t] = "invalid"],
              queue, FALSE, seq + 1)
    /\ submitted' = submitted \cup {t}
    /\ UNCHANGED <<up, read, readOf, restarts, ended>>

\* The id again: refused as a duplicate (an entry of its own, not modelled) while the runner holds it; one it no
\* longer holds is accepted anew, and the id has been given twice.
SubmitAgain(t) ==
    /\ up /\ t \in submitted /\ Batch(mem[t] = "none")
    /\ IF mem[t] # "none"
       THEN Change(mem, why, cause, queue, FALSE, seq + 1)
       ELSE Change([mem EXCEPT ![t] = "queued"], why, cause, Append(queue, t), FALSE, seq + 1)
    /\ UNCHANGED <<up, submitted, read, readOf, restarts, ended>>

Wait(t) ==
    /\ up /\ mem[t] \in ActiveStates
    /\ Change([mem EXCEPT ![t] = "waiting"], why, cause, queue, stopped, seq)
    /\ UNCHANGED <<up, seq, issued, reused, submitted, read, readOf, subs, restarts, ended>>

Run(t) ==
    /\ up /\ mem[t] = "waiting"
    /\ Change([mem EXCEPT ![t] = "working"], why, cause, queue, stopped, seq)
    /\ UNCHANGED <<up, seq, issued, reused, submitted, read, readOf, subs, restarts, ended>>

\* A child's turn ends with Grok's stopReason `stop`. finishAny: the runner before 2026-12-17, which finished the task
\* whatever the stop.
ChildEndWith(t, stop, finishAny) ==
    /\ up /\ t \in procs /\ mem[t] \in ActiveStates
    /\ ended' = [ended EXCEPT ![t] = stop]
    /\ IF stop = "end_turn" \/ finishAny
       THEN Change([mem EXCEPT ![t] = "finished"], why, cause, queue, stopped, seq)
       ELSE Change([mem EXCEPT ![t] = "refused"], [why EXCEPT ![t] = "stopped"], [cause EXCEPT ![t] = "stopped"],
                   queue, stopped, seq)
    /\ UNCHANGED <<up, seq, issued, reused, submitted, read, readOf, subs, restarts>>

ChildEnd(t, stop) == ChildEndWith(t, stop, FALSE)

Finish(t) == ChildEnd(t, "end_turn")

\* Why the harness may refuse a child: it failed; or its session/new, given `shape`, is not the shape it takes.
RefuseWhy(shape) == {"failed"} \cup (IF shape = ParentShape THEN {} ELSE {"params"})

RefuseWith(t, shape) ==
    /\ up /\ t \in procs /\ mem[t] \in ActiveStates
    /\ \E r \in RefuseWhy(shape) :
         Change([mem EXCEPT ![t] = "refused"], [why EXCEPT ![t] = r], [cause EXCEPT ![t] = r], queue, stopped, seq)
    /\ UNCHANGED <<up, seq, issued, reused, submitted, read, readOf, subs, restarts, ended>>

\* Every live task, cancelled for `event`, the AI told `label`.
Ended(m) == {t \in Tasks : m[t] \in Live}
CancelAll(event, label, st) ==
    LET gone == Ended(mem) IN
    Change([t \in Tasks |-> IF t \in gone THEN "cancelled" ELSE mem[t]],
           [t \in Tasks |-> IF t \in gone THEN label ELSE why[t]],
           [t \in Tasks |-> IF t \in gone THEN event ELSE cause[t]], <<>>, st, seq)

Cancel(t) ==
    /\ up /\ mem[t] \in Live
    /\ Change([mem EXCEPT ![t] = "cancelled"], [why EXCEPT ![t] = "user"], [cause EXCEPT ![t] = "user"],
              SelectSeq(queue, LAMBDA x : x # t), stopped, seq)
    /\ UNCHANGED <<up, seq, issued, reused, submitted, read, readOf, subs, restarts, ended>>

\* The host ends (grok_batch.turn_end, host_end): stop latches refill off, clear does not. `label` is what the code
\* tells the children of `event`.
EndWith(event, label) ==
    /\ up
    /\ CancelAll(event, label, event \in {"stop", "driver"})
    /\ UNCHANGED <<up, seq, issued, reused, submitted, read, readOf, subs, restarts, ended>>

End(event) == EndWith(event, event)

\* The driver process dies: memory gone, the ledger stays, its children may outlive it.
Crash ==
    /\ up /\ restarts < MaxRestarts
    /\ up' = FALSE /\ restarts' = restarts + 1
    /\ mem' = None /\ why' = NoWhy /\ cause' = NoWhy /\ queue' = <<>> /\ stopped' = FALSE /\ seq' = 0
    /\ procs' \in SUBSET procs
    /\ UNCHANGED <<issued, reused, disk, submitted, read, readOf, subs, ended>>

\* The next driver reads the ledger (persist: the runner keeps one) and ends what the old one left running (sweep).
BootWith(persist, sweep) ==
    LET d == IF persist THEN disk ELSE Empty
        lost == Ended(d.mem)
        m == [t \in Tasks |-> IF t \in lost THEN "cancelled" ELSE d.mem[t]]
        w == [t \in Tasks |-> IF t \in lost THEN "lost" ELSE d.why[t]]
        c == [t \in Tasks |-> IF t \in lost THEN "lost" ELSE d.cause[t]] IN
    /\ ~up /\ up' = TRUE
    /\ mem' = m /\ why' = w /\ cause' = c /\ queue' = <<>> /\ stopped' = d.stopped /\ seq' = d.seq
    /\ procs' = IF sweep THEN {} ELSE procs
    /\ disk' = IF persist THEN Snap(m, w, c, d.seq, d.stopped) ELSE disk
    /\ UNCHANGED <<issued, reused, submitted, read, readOf, subs, restarts, ended>>

Read ==
    /\ up /\ read' = mem /\ readOf' = submitted
    /\ UNCHANGED <<up, mem, why, cause, queue, stopped, seq, issued, reused, procs, disk, submitted, subs, restarts, ended>>

\* The code's actions but the ones a reversed witness changes: those are the parameters.
NextWith(persist, sweep, shape, errorLabel, finishAny) ==
    \/ \E t \in Tasks : Submit(t) \/ SubmitBad(t) \/ SubmitAgain(t) \/ Wait(t) \/ Run(t)
                        \/ (\E stop \in Stops \ {""} : ChildEndWith(t, stop, finishAny))
                        \/ RefuseWith(t, shape) \/ Cancel(t)
    \/ End("stop") \/ End("driver") \/ End("host") \/ End("cleared") \/ EndWith("error", errorLabel)
    \/ Crash \/ BootWith(persist, sweep) \/ Read

Next == NextWith(TRUE, TRUE, ChildShape, "error", FALSE)

Spec == Init /\ [][Next]_vars

\* The reversed witnesses' specs.
WipeSpec == Init /\ [][NextWith(FALSE, TRUE, ChildShape, "error", FALSE)]_vars
NoSweepSpec == Init /\ [][NextWith(TRUE, FALSE, ChildShape, "error", FALSE)]_vars
ClearedReasonSpec == Init /\ [][NextWith(TRUE, TRUE, ChildShape, "cleared", FALSE)]_vars
FinishAnyStopSpec == Init /\ [][NextWith(TRUE, TRUE, ChildShape, "error", TRUE)]_vars
\* MalformedSpec is Spec with ChildShape # ParentShape (its cfg).

TypeOK ==
    /\ up \in BOOLEAN /\ stopped \in BOOLEAN /\ reused \in BOOLEAN
    /\ mem \in [Tasks -> States] /\ read \in [Tasks -> States]
    /\ why \in [Tasks -> Reasons] /\ cause \in [Tasks -> Reasons]
    /\ queue \in Seq(Tasks) /\ procs \subseteq Tasks /\ submitted \subseteq Tasks /\ readOf \subseteq Tasks
    /\ seq \in Nat /\ issued \subseteq Nat
    /\ ended \in [Tasks -> Stops]

\* Every task the AI submitted is in the ledger it reads, in a state, across restarts: never absent.
NoSilentLoss ==
    /\ up => \A t \in submitted : mem[t] # "none"
    /\ \A t \in readOf : read[t] # "none"

\* Every refused or cancelled task (a lost one among them) carries its reason; a live or finished one none.
RefusedReported == \A t \in Tasks : (mem[t] \in {"refused", "cancelled"}) = (why[t] # "")

\* What the AI is told is what happened.
ReasonIsCause == why = cause

\* No id, batch or task, is given twice.
NoDuplicateIds == ~reused

CapacityRespected == Cardinality(Active(mem)) <= Cap

\* Stopped, nothing runs, and nothing waits to be started.
StoppedNoRefill == stopped => Active(mem) = {} /\ queue = <<>>

\* The queue is exactly the queued tasks, each once.
QueueIsQueued ==
    /\ {queue[i] : i \in 1..Len(queue)} = {t \in Tasks : mem[t] = "queued"}
    /\ Len(queue) = Cardinality({t \in Tasks : mem[t] = "queued"})

\* A running driver has a child process only for a task its ledger shows running.
NoOrphanChild == up => procs \subseteq Active(mem)

\* A child the driver starts with the parent's session shape is never refused for its session params.
WorkersCanRun == \A t \in Tasks : why[t] # "params"

\* A task is finished only when its child's turn ended end_turn: never with a turn Grok cancelled.
FinishedOnlyOnEndTurn == \A t \in Tasks : mem[t] = "finished" => ended[t] = "end_turn"
=============================================================================
