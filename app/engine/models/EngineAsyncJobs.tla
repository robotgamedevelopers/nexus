--------------------------- MODULE EngineAsyncJobs ---------------------------
\* Model of app/engine/async_jobs.{h,cpp} (AsyncJobCoordinator).
\* Proves at-most-once reply per request across worker-exit / deadline / cancel
\* races, connection-ID reuse isolation via monotonic (conn_id, generation),
\* process-group teardown in every terminal state, AI stop ("Stopped is stopped"),
\* worker_active tracking across post-cancel/timeout unwind, drain refusal while
\* any job is running, queued, unwinding, or awaiting reply flush, and clean shutdown.
\*
\* Queueing (row 3.9: the only limit in nexus is 1,024 children). The coordinator
\* keeps at most Workers worker threads (1,024 in the code; a resource bound, not a
\* refusal). A job with work that is submitted while every worker is busy is never
\* refused: it is "queued" in its AI's `waiting` queue, in submission order, and the
\* worker that frees next starts one in the same step (the code starts it under the
\* same lock). Across AIs the start is round-robin: `turn` holds the AIs with queued
\* jobs, and the freed worker takes the oldest job of the AI at its head, which then
\* goes to the back if it still has jobs waiting. So one AI that fills every worker
\* with long jobs and queues more cannot hold another AI back: while an AI waits,
\* no other AI starts more than one job before it starts its next (`bypass`). A queued job has no worker and no process group; it can be cancelled, its
\* AI stopped or its connection closed exactly as a running one, with the same one
\* reply (or none). Its deadline counts from its start, as v1.0.80's helper
\* timeout starts at spawn: DeadlineExpire is enabled only for a running job.
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Ais, ConnSlots, MaxGen, MaxJobs, Workers, Fault

\* Fault (each a reversed witness; "none" is the code):
\*   double_reply, leave_group_alive, ignore_conn_gen  (the first model's three)
\*   refuse_at_capacity      submit past the busy workers refuses the job
\*   start_out_of_order      a freed worker takes any queued job, not its AI's oldest
\*   global_fifo             a freed worker takes the oldest queued job of any AI
\*                           (submission order across AIs, no round-robin)
\*   start_cancelled_queued  a queued job that ends stays in `waiting`, and a
\*                           freed worker still starts it
\*   no_start_on_free        a freed worker never takes a queued job

JobStates == {"unused", "running", "queued", "refused", "finished", "failed",
              "timed_out", "cancelled", "conn_closed", "ai_stopped", "engine_closed"}
LiveStates == {"running", "queued"}
ReplyKinds == {"finish", "error", "timeout", "cancel", "stop"}

VARIABLES engineOpen, connOpen, connGen, nextGen, aiStopped,
          nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
          workerActive, replyClaimed, queued, deliveredLog, drainAllowed,
          waiting, turn, bypass, everStarted

vars == <<engineOpen, connOpen, connGen, nextGen, aiStopped,
          nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
          workerActive, replyClaimed, queued, deliveredLog, drainAllowed,
          waiting, turn, bypass, everStarted>>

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
    /\ waiting = [a \in Ais |-> <<>>]
    /\ turn = <<>>
    /\ bypass = [a \in Ais |-> [b \in Ais |-> 0]]
    /\ everStarted = [j \in 1..MaxJobs |-> FALSE]

ConnActive(c, g) ==
    /\ connOpen[c]
    /\ (Fault = "ignore_conn_gen" \/ connGen[c] = g)

AnyLive == \E j \in 1..MaxJobs : jobState[j] \in LiveStates
AnyWorkerActive == \E j \in 1..MaxJobs : workerActive[j]
Busy == Cardinality({j \in 1..MaxJobs : workerActive[j]})
Range(s) == {s[i] : i \in DOMAIN s}
NoneWaiting == \A a \in Ais : waiting[a] = <<>>
AllWaiting == UNION {Range(waiting[a]) : a \in Ais}
Min(S) == CHOOSE x \in S : \A y \in S : x <= y
Drop(s, x) == SelectSeq(s, LAMBDA y : y # x)

\* `waiting` and `turn` after the jobs in `ended` have left them (every way a queued job ends).
UnqueueW(ended) ==
    IF Fault = "start_cancelled_queued" THEN waiting
    ELSE [a \in Ais |-> SelectSeq(waiting[a], LAMBDA x : x \notin ended)]
UnqueueT(ended) ==
    IF Fault = "start_cancelled_queued" THEN turn
    ELSE SelectSeq(turn, LAMBDA a : UnqueueW(ended)[a] # <<>>)
Unqueue(ended) ==
    /\ waiting' = UnqueueW(ended)
    /\ turn' = UnqueueT(ended)
    /\ UNCHANGED bypass

\* The job a worker freed by job j takes (0: none): the oldest of the AI at the head of `turn`.
StartChoices(j) ==
    IF ~workerActive[j] \/ turn = <<>> \/ Fault = "no_start_on_free" THEN {0}
    ELSE IF Fault = "start_out_of_order" THEN AllWaiting
    ELSE IF Fault = "global_fifo" THEN {Min(AllWaiting)}
    ELSE {Head(waiting[Head(turn)])}

\* A worker frees from job j (whose own next state is jNext): it takes job h (0: none)
\* off its AI's queue in the same step; that AI goes to the back of `turn` if it still
\* has jobs waiting. h runs; with start_cancelled_queued h may have ended already and
\* its program still runs. Each other waiting AI counts one more start it was bypassed by.
FreeAndStart(j, jNext, h) ==
    LET s == jobAi[h]
        w2 == [waiting EXCEPT ![s] = Drop(@, h)]
    IN
    /\ jobState' = [k \in 1..MaxJobs |->
                    IF k = j THEN jNext
                    ELSE IF k = h /\ jobState[k] = "queued" THEN "running"
                    ELSE jobState[k]]
    /\ groupAlive' = [k \in 1..MaxJobs |->
                      IF k = j THEN FALSE ELSE IF k = h THEN TRUE ELSE groupAlive[k]]
    /\ workerActive' = [k \in 1..MaxJobs |->
                        IF k = j THEN FALSE ELSE IF k = h THEN TRUE ELSE workerActive[k]]
    /\ everStarted' = [k \in 1..MaxJobs |-> IF k = h THEN TRUE ELSE everStarted[k]]
    /\ IF h = 0
       THEN UNCHANGED <<waiting, turn, bypass>>
       ELSE /\ waiting' = w2
            /\ turn' = IF w2[s] # <<>> THEN Append(Drop(turn, s), s) ELSE Drop(turn, s)
            /\ bypass' = [a \in Ais |->
                          IF a = s THEN [b \in Ais |-> 0]
                          ELSE IF waiting[a] # <<>> THEN [bypass[a] EXCEPT ![s] = @ + 1]
                          ELSE bypass[a]]

OpenConnection(c) ==
    /\ engineOpen
    /\ ~connOpen[c]
    /\ nextGen < MaxGen
    /\ connOpen' = [connOpen EXCEPT ![c] = TRUE]
    /\ nextGen' = nextGen + 1
    /\ connGen' = [connGen EXCEPT ![c] = nextGen + 1]
    /\ UNCHANGED <<engineOpen, aiStopped, nextJob, jobState, jobAi,
                   jobConn, jobGen, groupAlive, workerActive, replyClaimed,
                   queued, deliveredLog, drainAllowed, waiting, turn, bypass, everStarted>>

\* A job with work: it runs now if a worker is free and none waits, else it is queued
\* behind the others (never refused for capacity).
Submit(ai, c) ==
    /\ engineOpen
    /\ connOpen[c]
    /\ ~aiStopped[ai]
    /\ nextJob < MaxJobs
    /\ LET j == nextJob + 1
           free == Busy < Workers /\ NoneWaiting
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
       /\ waiting' = IF st = "queued" THEN [waiting EXCEPT ![ai] = Append(@, j)] ELSE waiting
       /\ turn' = IF st = "queued" /\ waiting[ai] = <<>> THEN Append(turn, ai) ELSE turn
       /\ bypass' = IF st = "queued" /\ waiting[ai] = <<>> THEN [bypass EXCEPT ![ai] = [b \in Ais |-> 0]]
                    ELSE bypass
       /\ drainAllowed' = FALSE
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   queued, deliveredLog>>

\* Worker finishes normal execution (if running) or finishes unwinding after
\* timeout / cancel / stop / connection close (clearing workerActive[j]); the worker
\* it frees starts the next queued job (round-robin across AIs). For a workerless wait it is complete().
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
       /\ \E h \in StartChoices(j) :
            FreeAndStart(j, IF wasRunning THEN "finished" ELSE jobState[j], h)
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
       /\ \E h \in StartChoices(j) : FreeAndStart(j, "failed", h)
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
                   queued, deliveredLog, waiting, turn, bypass, everStarted>>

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
                   waiting, turn, bypass, everStarted>>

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
                   waiting, turn, bypass, everStarted>>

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
       /\ Unqueue({j})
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
       /\ Unqueue(ending)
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
       /\ Unqueue(ending)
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
                   waiting, turn, bypass, everStarted>>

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
                   workerActive, replyClaimed, drainAllowed, waiting, turn, bypass, everStarted>>

RequestDrain ==
    /\ engineOpen
    /\ drainAllowed' = (~AnyLive /\ ~AnyWorkerActive /\ queued = {})
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
                   workerActive, replyClaimed, queued, deliveredLog, waiting, turn, bypass, everStarted>>

EngineClose ==
    /\ engineOpen
    /\ engineOpen' = FALSE
    /\ connOpen' = [c \in ConnSlots |-> FALSE]
    /\ jobState' = [j \in 1..MaxJobs |->
                    IF jobState[j] \in LiveStates THEN "engine_closed" ELSE jobState[j]]
    /\ groupAlive' = [j \in 1..MaxJobs |-> FALSE]
    /\ workerActive' = [j \in 1..MaxJobs |-> FALSE]
    /\ queued' = {}
    /\ waiting' = [a \in Ais |-> <<>>]
    /\ turn' = <<>>
    /\ UNCHANGED bypass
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

\* The round-robin check's actions (EngineAsyncJobsFair.cfg): every step that adds to, takes from or ends
\* a queued job (submit, a worker freeing by finish or failure, cancel, AI stop and resume), and none of
\* the steps that only move replies, end the engine or wait without a worker. Spec, with every action, is
\* checked at smaller sizes; at the four jobs round-robin needs (one running, two of one AI queued ahead of
\* another's one), Spec has tens of millions of states, past the per-PR job's 2-minute limit.
FairNext ==
    \/ \E c \in ConnSlots : OpenConnection(c)
    \/ \E ai \in Ais, c \in ConnSlots : Submit(ai, c)
    \/ \E j \in 1..MaxJobs : WorkerFinish(j) \/ WorkerFail(j) \/ CancelRequest(j)
    \/ \E ai \in Ais : StopAi(ai) \/ ResumeAi(ai)

FairSpec == Init /\ [][FairNext]_vars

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
    /\ waiting \in [Ais -> Seq(1..MaxJobs)]
    /\ turn \in Seq(Ais)
    /\ bypass \in [Ais -> [Ais -> 0..MaxJobs]]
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
                    /\ queued = {} /\ NoneWaiting /\ turn = <<>>)

\* No job is refused because workers are busy: it waits instead.
NoCapacityRefusal ==
    \A j \in 1..MaxJobs : jobState[j] # "refused"

\* At most Workers workers are busy (the code's bound on threads).
WorkerBound ==
    Busy <= Workers

\* No worker idles while a job waits: a queued job means every worker is busy.
WorkConserving ==
    ~NoneWaiting => Busy = Workers

\* Each AI's `waiting` holds exactly its queued jobs, each once, oldest first; none has a worker or a
\* group; `turn` holds each AI with a job waiting, once.
WaitingIsTheQueuedJobs ==
    /\ \A a \in Ais : \A i \in DOMAIN waiting[a] :
           jobState[waiting[a][i]] = "queued" /\ jobAi[waiting[a][i]] = a
    /\ \A j \in 1..MaxJobs : jobState[j] = "queued" => j \in Range(waiting[jobAi[j]])
    /\ \A a \in Ais : \A i, k \in DOMAIN waiting[a] : i < k => waiting[a][i] < waiting[a][k]
    /\ \A j \in 1..MaxJobs : jobState[j] = "queued" => (~workerActive[j] /\ ~groupAlive[j] /\ ~everStarted[j])
    /\ Range(turn) = {a \in Ais : waiting[a] # <<>>}
    /\ Len(turn) = Cardinality(Range(turn))

\* An AI's queued jobs start in its submission order: none starts while an older one of the same AI waits.
StartsInSubmissionOrder ==
    \A j, k \in 1..MaxJobs : (j < k /\ jobAi[j] = jobAi[k] /\ jobState[j] = "queued") => ~everStarted[k]

\* Round-robin across AIs: while an AI has a job waiting, no other AI starts more than one job before
\* it starts its next. One AI filling every worker with long jobs cannot hold another back.
RoundRobin ==
    \A a, b \in Ais : (a # b /\ waiting[a] # <<>>) => bypass[a][b] <= 1

\* Under fairness a queued job leaves the queue: it starts when a worker frees, or ends.
QueuedEventuallyLeaves ==
    \A j \in 1..MaxJobs : (jobState[j] = "queued") ~> (jobState[j] # "queued")
=============================================================================
