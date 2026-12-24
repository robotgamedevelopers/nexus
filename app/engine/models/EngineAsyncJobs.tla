--------------------------- MODULE EngineAsyncJobs ---------------------------
\* Model of app/engine/async_jobs.{h,cpp} (AsyncJobCoordinator).
\* Proves at-most-once reply per request across worker-exit / deadline / cancel
\* races, connection-ID reuse isolation via monotonic (conn_id, generation),
\* process-group teardown in every terminal state, AI stop ("Stopped is stopped"),
\* worker_active tracking across post-cancel/timeout unwind, drain refusal while
\* any job is running, queued, unwinding, or awaiting reply flush, and clean shutdown.
\*
\* Queueing (row 3.9: the only limit in nexus is 1,024 children). The coordinator
\* keeps at most Workers worker threads for each AI (1,024 in the code; a resource
\* bound, not a refusal), in a room of that AI's own, so no AI's job waits for
\* another's worker. A job with work that is submitted while its AI's workers are
\* all busy is never refused: it is "queued" in `waiting`, in submission order, and
\* the worker of its AI's that frees next takes that AI's oldest in the same step
\* (the code starts it under the same lock). `waiting` is every room's queue
\* together, by age. Two things are left out: the admin guards' room, whose jobs start
\* whatever the admin's others do, and the descriptor slots a job may wait for once it
\* has its worker (AsyncRoomSlots.tla). A queued job has no worker and no process group; it can be cancelled, its
\* AI stopped or its connection closed exactly as a running one, with the same one
\* reply (or none). Its deadline counts from its start, as v1.0.80's helper
\* timeout starts at spawn: DeadlineExpire is enabled only for a running job.
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Ais, ConnSlots, MaxGen, MaxJobs, Workers, Fault

\* Fault (each a reversed witness; "none" is the code):
\*   double_reply, leave_group_alive, ignore_conn_gen  (the first model's three)
\*   refuse_at_capacity      submit past the busy workers refuses the job
\*   start_out_of_order      a freed worker takes any queued job, not the head
\*   start_cancelled_queued  a queued job that ends stays in `waiting`, and a
\*                           freed worker still starts it
\*   no_start_on_free        a freed worker never takes a queued job
\*   one_room                all AIs share the same Workers workers and one queue

JobStates == {"unused", "running", "queued", "refused", "finished", "failed",
              "timed_out", "cancelled", "conn_closed", "ai_stopped", "engine_closed"}
LiveStates == {"running", "queued"}
ReplyKinds == {"finish", "error", "timeout", "cancel", "stop"}

VARIABLES engineOpen, connOpen, connGen, nextGen, aiStopped,
          nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
          workerActive, replyClaimed, queued, deliveredLog, drainAllowed,
          waiting, everStarted

vars == <<engineOpen, connOpen, connGen, nextGen, aiStopped,
          nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
          workerActive, replyClaimed, queued, deliveredLog, drainAllowed,
          waiting, everStarted>>

DefaultAi == CHOOSE a \in Ais : TRUE
DefaultConn == CHOOSE c \in ConnSlots : TRUE

Init ==
    /\ engineOpen = TRUE
    /\ connOpen = [c \in ConnSlots |-> FALSE]
    /\ connGen = [c \in ConnSlots |-> 0]
    /\ nextGen = 0
    /\ aiStopped = [a \in Ais |-> FALSE]
    /\ nextJob = 0
    /\ jobState = [j \in 1..MaxJobs |-> "unused"]
    /\ jobAi = [j \in 1..MaxJobs |-> DefaultAi]
    /\ jobConn = [j \in 1..MaxJobs |-> DefaultConn]
    /\ jobGen = [j \in 1..MaxJobs |-> 0]
    /\ groupAlive = [j \in 1..MaxJobs |-> FALSE]
    /\ workerActive = [j \in 1..MaxJobs |-> FALSE]
    /\ replyClaimed = [j \in 1..MaxJobs |-> FALSE]
    /\ queued = {}
    /\ deliveredLog = {}
    /\ drainAllowed = FALSE
    /\ waiting = <<>>
    /\ everStarted = [j \in 1..MaxJobs |-> FALSE]

ConnActive(c, g) ==
    /\ connOpen[c]
    /\ (Fault = "ignore_conn_gen" \/ connGen[c] = g)

AnyLive == \E j \in 1..MaxJobs : jobState[j] \in LiveStates
AnyWorkerActive == \E j \in 1..MaxJobs : workerActive[j]
\* Whether two AIs' jobs share a room.
SameRoom(a, b) == Fault = "one_room" \/ a = b
Busy(ai) == Cardinality({j \in 1..MaxJobs : workerActive[j] /\ SameRoom(jobAi[j], ai)})
Range(s) == {s[i] : i \in DOMAIN s}
RemoveAt(s, i) == SubSeq(s, 1, i - 1) \o SubSeq(s, i + 1, Len(s))

\* `waiting` after the jobs in `ended` have left it (every way a queued job ends).
Unqueue(ended) ==
    IF Fault = "start_cancelled_queued" THEN waiting
    ELSE SelectSeq(waiting, LAMBDA x : x \notin ended)

\* The index into `waiting` a worker freed by job j takes (0: none): of its own room's.
StartChoices(j) ==
    LET own == {i \in DOMAIN waiting : SameRoom(jobAi[waiting[i]], jobAi[j])} IN
    IF ~workerActive[j] \/ own = {} \/ Fault = "no_start_on_free" THEN {0}
    ELSE IF Fault = "start_out_of_order" THEN own
    ELSE {CHOOSE i \in own : \A k \in own : i <= k}

\* The job at index i of `waiting` (0: none).
StartedJob(i) == IF i = 0 THEN 0 ELSE waiting[i]

\* A worker frees from job j (whose own next state is jNext): it takes job h (0: none)
\* off `waiting` in the same step. h runs; with start_cancelled_queued h may have ended
\* already and its program still runs.
FreeAndStart(j, jNext, i) ==
    LET h == StartedJob(i) IN
    /\ jobState' = [k \in 1..MaxJobs |->
                    IF k = j THEN jNext
                    ELSE IF k = h /\ jobState[k] = "queued" THEN "running"
                    ELSE jobState[k]]
    /\ groupAlive' = [k \in 1..MaxJobs |->
                      IF k = j THEN FALSE ELSE IF k = h THEN TRUE ELSE groupAlive[k]]
    /\ workerActive' = [k \in 1..MaxJobs |->
                        IF k = j THEN FALSE ELSE IF k = h THEN TRUE ELSE workerActive[k]]
    /\ everStarted' = [k \in 1..MaxJobs |-> IF k = h THEN TRUE ELSE everStarted[k]]
    /\ waiting' = IF i = 0 THEN waiting ELSE RemoveAt(waiting, i)

OpenConnection(c) ==
    /\ engineOpen
    /\ ~connOpen[c]
    /\ nextGen < MaxGen
    /\ connOpen' = [connOpen EXCEPT ![c] = TRUE]
    /\ nextGen' = nextGen + 1
    /\ connGen' = [connGen EXCEPT ![c] = nextGen + 1]
    /\ UNCHANGED <<engineOpen, aiStopped, nextJob, jobState, jobAi,
                   jobConn, jobGen, groupAlive, workerActive, replyClaimed,
                   queued, deliveredLog, drainAllowed, waiting, everStarted>>

\* A job with work: it runs now if a worker of its AI's is free and none of its AI's
\* waits, else it is queued behind them (never refused for capacity).
Submit(ai, c) ==
    /\ engineOpen
    /\ connOpen[c]
    /\ ~aiStopped[ai]
    /\ nextJob < MaxJobs
    /\ LET j == nextJob + 1
           free == /\ Busy(ai) < Workers
                   /\ \A i \in DOMAIN waiting : ~SameRoom(jobAi[waiting[i]], ai)
           st == IF free THEN "running"
                 ELSE IF Fault = "refuse_at_capacity" THEN "refused"
                 ELSE "queued"
       IN
       /\ nextJob' = j
       /\ jobState' = [jobState EXCEPT ![j] = st]
       /\ jobAi' = [jobAi EXCEPT ![j] = ai]
       /\ jobConn' = [jobConn EXCEPT ![j] = c]
       /\ jobGen' = [jobGen EXCEPT ![j] = connGen[c]]
       /\ groupAlive' = [groupAlive EXCEPT ![j] = free]
       /\ workerActive' = [workerActive EXCEPT ![j] = free]
       /\ everStarted' = [everStarted EXCEPT ![j] = free]
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = FALSE]
       /\ waiting' = IF st = "queued" THEN Append(waiting, j) ELSE waiting
       /\ drainAllowed' = FALSE
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   queued, deliveredLog>>

\* Worker finishes normal execution (if running) or finishes unwinding after
\* timeout / cancel / stop / connection close (clearing workerActive[j]); the worker
\* it frees takes its AI's oldest in `waiting`. For a workerless wait it is complete().
WorkerFinish(j) ==
    /\ engineOpen
    /\ \/ workerActive[j]
       \/ jobState[j] = "running"
       \/ (Fault = "double_reply" /\ jobState[j] = "timed_out")
    /\ LET c == jobConn[j]
           g == jobGen[j]
           wasRunning == jobState[j] = "running"
           canQueue == ConnActive(c, g) /\
                       ((wasRunning /\ ~replyClaimed[j]) \/
                        (Fault = "double_reply" /\ jobState[j] = "timed_out"))
       IN
       /\ \E i \in StartChoices(j) :
            FreeAndStart(j, IF wasRunning THEN "finished" ELSE jobState[j], i)
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = replyClaimed[j] \/ canQueue]
       /\ queued' = IF canQueue THEN queued \cup {<<j, c, g, "finish">>} ELSE queued
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, deliveredLog, drainAllowed>>

\* Worker throws an exception while running -> state "failed", reply kind "error" (never "cancel").
WorkerFail(j) ==
    /\ engineOpen
    /\ jobState[j] = "running"
    /\ LET c == jobConn[j]
           g == jobGen[j]
           canQueue == ConnActive(c, g) /\ ~replyClaimed[j]
       IN
       /\ \E i \in StartChoices(j) : FreeAndStart(j, "failed", i)
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = replyClaimed[j] \/ canQueue]
       /\ queued' = IF canQueue THEN queued \cup {<<j, c, g, "error">>} ELSE queued
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, deliveredLog, drainAllowed>>

\* Event-driven async wait (e.g. child_batch_wait): no off-loop worker thread, so never queued.
SubmitWait(ai, c) ==
    /\ engineOpen
    /\ connOpen[c]
    /\ ~aiStopped[ai]
    /\ nextJob < MaxJobs
    /\ LET j == nextJob + 1 IN
       /\ nextJob' = j
       /\ jobState' = [jobState EXCEPT ![j] = "running"]
       /\ jobAi' = [jobAi EXCEPT ![j] = ai]
       /\ jobConn' = [jobConn EXCEPT ![j] = c]
       /\ jobGen' = [jobGen EXCEPT ![j] = connGen[c]]
       /\ groupAlive' = [groupAlive EXCEPT ![j] = TRUE]
       /\ workerActive' = [workerActive EXCEPT ![j] = FALSE]
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = FALSE]
       /\ drainAllowed' = FALSE
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   queued, deliveredLog, waiting, everStarted>>

\* Post-submit synchronous rejection (abort_without_reply): strictly for workerless waits; 0 queued completions.
AbortSilent(j) ==
    /\ engineOpen
    /\ jobState[j] = "running"
    /\ ~workerActive[j]
    /\ jobState' = [jobState EXCEPT ![j] = "cancelled"]
    /\ groupAlive' = [groupAlive EXCEPT ![j] = FALSE]
    /\ workerActive' = [workerActive EXCEPT ![j] = FALSE]
    /\ replyClaimed' = [replyClaimed EXCEPT ![j] = TRUE]
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, queued, deliveredLog, drainAllowed,
                   waiting, everStarted>>

\* A deadline counts from the job's start: a queued job never times out while it waits.
DeadlineExpire(j) ==
    /\ engineOpen
    /\ jobState[j] = "running"
    /\ LET c == jobConn[j]
           g == jobGen[j]
           canQueue == ConnActive(c, g) /\ ~replyClaimed[j]
       IN
       /\ jobState' = [jobState EXCEPT ![j] = "timed_out"]
       /\ groupAlive' = [groupAlive EXCEPT ![j] = IF Fault = "leave_group_alive" THEN TRUE ELSE FALSE]
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = replyClaimed[j] \/ canQueue]
       /\ queued' = IF canQueue THEN queued \cup {<<j, c, g, "timeout">>} ELSE queued
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, workerActive, deliveredLog, drainAllowed,
                   waiting, everStarted>>

\* Cancels a running or a queued job; a queued one leaves `waiting` and never starts.
CancelRequest(j) ==
    /\ engineOpen
    /\ jobState[j] \in LiveStates
    /\ LET c == jobConn[j]
           g == jobGen[j]
           canQueue == ConnActive(c, g) /\ ~replyClaimed[j]
       IN
       /\ jobState' = [jobState EXCEPT ![j] = "cancelled"]
       /\ groupAlive' = [groupAlive EXCEPT ![j] = IF Fault = "leave_group_alive" THEN TRUE ELSE FALSE]
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = replyClaimed[j] \/ canQueue]
       /\ queued' = IF canQueue THEN queued \cup {<<j, c, g, "cancel">>} ELSE queued
       /\ waiting' = Unqueue({j})
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, workerActive, deliveredLog, drainAllowed,
                   everStarted>>

CloseConnection(c) ==
    /\ engineOpen
    /\ connOpen[c]
    /\ LET ending == {j \in 1..MaxJobs : jobState[j] \in LiveStates /\ jobConn[j] = c} IN
       /\ connOpen' = [connOpen EXCEPT ![c] = FALSE]
       /\ jobState' = [j \in 1..MaxJobs |-> IF j \in ending THEN "conn_closed" ELSE jobState[j]]
       /\ groupAlive' = [j \in 1..MaxJobs |->
                         IF j \in ending
                         THEN (IF Fault = "leave_group_alive" THEN TRUE ELSE FALSE)
                         ELSE groupAlive[j]]
       /\ queued' = IF Fault = "ignore_conn_gen"
                    THEN queued
                    ELSE {q \in queued : q[2] # c}
       /\ waiting' = Unqueue(ending)
    /\ UNCHANGED <<engineOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, workerActive, replyClaimed,
                   deliveredLog, drainAllowed, everStarted>>

StopAi(ai) ==
    /\ engineOpen
    /\ ~aiStopped[ai]
    /\ LET ending == {j \in 1..MaxJobs : jobState[j] \in LiveStates /\ jobAi[j] = ai}
           newStops == {<<j, jobConn[j], jobGen[j], "stop">> :
                        j \in {k \in ending : ConnActive(jobConn[k], jobGen[k]) /\ ~replyClaimed[k]}}
       IN
       /\ aiStopped' = [aiStopped EXCEPT ![ai] = TRUE]
       /\ jobState' = [j \in 1..MaxJobs |-> IF j \in ending THEN "ai_stopped" ELSE jobState[j]]
       /\ groupAlive' = [j \in 1..MaxJobs |-> IF j \in ending THEN FALSE ELSE groupAlive[j]]
       /\ replyClaimed' = [j \in 1..MaxJobs |->
                           IF j \in ending /\ ConnActive(jobConn[j], jobGen[j])
                           THEN TRUE ELSE replyClaimed[j]]
       /\ queued' = queued \cup newStops
       /\ waiting' = Unqueue(ending)
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen,
                   nextJob, jobAi, jobConn, jobGen, workerActive, deliveredLog, drainAllowed,
                   everStarted>>

ResumeAi(ai) ==
    /\ engineOpen
    /\ aiStopped[ai]
    /\ aiStopped' = [aiStopped EXCEPT ![ai] = FALSE]
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen,
                   nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
                   workerActive, replyClaimed, queued, deliveredLog, drainAllowed,
                   waiting, everStarted>>

DeliverReply(item) ==
    /\ engineOpen
    /\ item \in queued
    /\ LET j == item[1]
           c == item[2]
           g == item[3]
           k == item[4]
           alreadyDelivered == \E e \in deliveredLog : e[1] = j
           canDeliver == ConnActive(c, g) /\ (Fault = "double_reply" \/ ~alreadyDelivered)
       IN
       /\ queued' = queued \ {item}
       /\ deliveredLog' = IF canDeliver
                          THEN deliveredLog \cup {<<j, c, g, connGen[c], k>>}
                          ELSE deliveredLog
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
                   workerActive, replyClaimed, drainAllowed, waiting, everStarted>>

RequestDrain ==
    /\ engineOpen
    /\ drainAllowed' = (~AnyLive /\ ~AnyWorkerActive /\ queued = {})
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
                   workerActive, replyClaimed, queued, deliveredLog, waiting, everStarted>>

EngineClose ==
    /\ engineOpen
    /\ engineOpen' = FALSE
    /\ connOpen' = [c \in ConnSlots |-> FALSE]
    /\ jobState' = [j \in 1..MaxJobs |->
                    IF jobState[j] \in LiveStates THEN "engine_closed" ELSE jobState[j]]
    /\ groupAlive' = [j \in 1..MaxJobs |-> FALSE]
    /\ workerActive' = [j \in 1..MaxJobs |-> FALSE]
    /\ queued' = {}
    /\ waiting' = <<>>
    /\ UNCHANGED <<connGen, nextGen, aiStopped, nextJob, jobAi, jobConn, jobGen,
                   replyClaimed, deliveredLog, drainAllowed, everStarted>>

Next ==
    \/ \E c \in ConnSlots : OpenConnection(c) \/ CloseConnection(c)
    \/ \E ai \in Ais, c \in ConnSlots : Submit(ai, c) \/ SubmitWait(ai, c)
    \/ \E j \in 1..MaxJobs :
        \/ WorkerFinish(j)
        \/ WorkerFail(j)
        \/ AbortSilent(j)
        \/ DeadlineExpire(j)
        \/ CancelRequest(j)
    \/ \E ai \in Ais : StopAi(ai) \/ ResumeAi(ai)
    \/ \E item \in queued : DeliverReply(item)
    \/ RequestDrain
    \/ EngineClose

Spec == Init /\ [][Next]_vars

\* Every worker eventually returns (its work ends, or is cancelled, timed out or stopped).
LiveSpec == Spec /\ \A j \in 1..MaxJobs : WF_vars(WorkerFinish(j))

TypeOK ==
    /\ engineOpen \in BOOLEAN
    /\ connOpen \in [ConnSlots -> BOOLEAN]
    /\ connGen \in [ConnSlots -> 0..MaxGen]
    /\ nextGen \in 0..MaxGen
    /\ aiStopped \in [Ais -> BOOLEAN]
    /\ nextJob \in 0..MaxJobs
    /\ jobState \in [1..MaxJobs -> JobStates]
    /\ jobAi \in [1..MaxJobs -> Ais]
    /\ jobConn \in [1..MaxJobs -> ConnSlots]
    /\ jobGen \in [1..MaxJobs -> 0..MaxGen]
    /\ groupAlive \in [1..MaxJobs -> BOOLEAN]
    /\ workerActive \in [1..MaxJobs -> BOOLEAN]
    /\ replyClaimed \in [1..MaxJobs -> BOOLEAN]
    /\ queued \subseteq ((1..MaxJobs) \X ConnSlots \X (1..MaxGen) \X ReplyKinds)
    /\ deliveredLog \subseteq ((1..MaxJobs) \X ConnSlots \X (1..MaxGen) \X (1..MaxGen) \X ReplyKinds)
    /\ drainAllowed \in BOOLEAN
    /\ waiting \in Seq(1..MaxJobs)
    /\ everStarted \in [1..MaxJobs -> BOOLEAN]

AtMostOneReplyPerRequest ==
    \A j \in 1..MaxJobs : Cardinality({e \in deliveredLog : e[1] = j}) <= 1

NoReplyToWrongGeneration ==
    \A e \in deliveredLog : e[3] = e[4]

NoGroupAliveWhenTerminal ==
    \A j \in 1..MaxJobs : jobState[j] \notin {"unused", "running"} => ~groupAlive[j]

StoppedAiHasNoRunningJobs ==
    \A ai \in Ais : aiStopped[ai] =>
        (\A j \in 1..MaxJobs : jobAi[j] = ai => (jobState[j] \notin LiveStates /\ ~groupAlive[j]))

DrainNeverCutsRunningWork ==
    drainAllowed => (~AnyLive /\ ~AnyWorkerActive /\ queued = {})

CloseTerminatesCleanly ==
    ~engineOpen => ((\A j \in 1..MaxJobs : jobState[j] \notin LiveStates /\ ~groupAlive[j] /\ ~workerActive[j])
                    /\ queued = {} /\ waiting = <<>>)

\* No job is refused because workers are busy: it waits instead.
NoCapacityRefusal ==
    \A j \in 1..MaxJobs : jobState[j] # "refused"

\* At most Workers workers of an AI's are busy (the code's bound on threads).
OwnBusy(ai) == Cardinality({j \in 1..MaxJobs : workerActive[j] /\ jobAi[j] = ai})
WorkerBound ==
    \A ai \in Ais : OwnBusy(ai) <= Workers

\* A job waits only behind its own AI's: a queued job means all of that AI's workers are busy with its own jobs,
\* whatever every other AI does.
WorkConserving ==
    \A i \in DOMAIN waiting : OwnBusy(jobAi[waiting[i]]) = Workers

\* `waiting` holds exactly the queued jobs, each once, oldest first; none has a worker or a group.
WaitingIsTheQueuedJobs ==
    /\ \A i \in DOMAIN waiting : jobState[waiting[i]] = "queued"
    /\ \A j \in 1..MaxJobs : jobState[j] = "queued" => j \in Range(waiting)
    /\ \A i, k \in DOMAIN waiting : i < k => waiting[i] < waiting[k]
    /\ \A j \in 1..MaxJobs : jobState[j] = "queued" => (~workerActive[j] /\ ~groupAlive[j] /\ ~everStarted[j])

\* An AI's queued jobs start in submission order: none starts while an older one of its still waits.
StartsInSubmissionOrder ==
    \A j, k \in 1..MaxJobs : (j < k /\ jobAi[j] = jobAi[k] /\ jobState[j] = "queued") => ~everStarted[k]

\* Under fairness a queued job leaves the queue: it starts when a worker frees, or ends.
QueuedEventuallyLeaves ==
    \A j \in 1..MaxJobs : (jobState[j] = "queued") ~> (jobState[j] # "queued")
=============================================================================
