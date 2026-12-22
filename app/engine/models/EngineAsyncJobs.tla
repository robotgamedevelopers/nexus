--------------------------- MODULE EngineAsyncJobs ---------------------------
\* Model of app/engine/async_jobs.{h,cpp} (AsyncJobCoordinator).
\* Proves at-most-once reply per request across worker-exit / deadline / cancel
\* races, connection-ID reuse isolation via monotonic (conn_id, generation),
\* process-group teardown in every terminal state, AI stop ("Stopped is stopped"),
\* worker_active tracking across post-cancel/timeout unwind, drain refusal while
\* any job is running, unwinding, or awaiting reply flush, and clean shutdown.
EXTENDS Integers, FiniteSets

CONSTANTS Ais, ConnSlots, MaxGen, MaxJobs, Fault

JobStates == {"unused", "running", "finished", "failed", "timed_out",
              "cancelled", "conn_closed", "ai_stopped", "engine_closed"}
ReplyKinds == {"finish", "error", "timeout", "cancel", "stop"}

VARIABLES engineOpen, connOpen, connGen, nextGen, aiStopped,
          nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
          workerActive, replyClaimed, queued, deliveredLog, drainAllowed

vars == <<engineOpen, connOpen, connGen, nextGen, aiStopped,
          nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
          workerActive, replyClaimed, queued, deliveredLog, drainAllowed>>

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

ConnActive(c, g) ==
    /\ connOpen[c]
    /\ (Fault = "ignore_conn_gen" \/ connGen[c] = g)

AnyRunning == \E j \in 1..MaxJobs : jobState[j] = "running"
AnyWorkerActive == \E j \in 1..MaxJobs : workerActive[j]

OpenConnection(c) ==
    /\ engineOpen
    /\ ~connOpen[c]
    /\ nextGen < MaxGen
    /\ connOpen' = [connOpen EXCEPT ![c] = TRUE]
    /\ nextGen' = nextGen + 1
    /\ connGen' = [connGen EXCEPT ![c] = nextGen + 1]
    /\ UNCHANGED <<engineOpen, aiStopped, nextJob, jobState, jobAi,
                   jobConn, jobGen, groupAlive, workerActive, replyClaimed,
                   queued, deliveredLog, drainAllowed>>

Submit(ai, c) ==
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
       /\ workerActive' = [workerActive EXCEPT ![j] = TRUE]
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = FALSE]
       /\ drainAllowed' = FALSE
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   queued, deliveredLog>>

\* Worker finishes normal execution (if running) or finishes unwinding after
\* timeout / cancel / stop / connection close (clearing workerActive[j]).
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
       /\ jobState' = [jobState EXCEPT ![j] = IF wasRunning THEN "finished" ELSE jobState[j]]
       /\ groupAlive' = [groupAlive EXCEPT ![j] = FALSE]
       /\ workerActive' = [workerActive EXCEPT ![j] = FALSE]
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
       /\ jobState' = [jobState EXCEPT ![j] = "failed"]
       /\ groupAlive' = [groupAlive EXCEPT ![j] = FALSE]
       /\ workerActive' = [workerActive EXCEPT ![j] = FALSE]
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = replyClaimed[j] \/ canQueue]
       /\ queued' = IF canQueue THEN queued \cup {<<j, c, g, "error">>} ELSE queued
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, deliveredLog, drainAllowed>>

\* Event-driven async wait (e.g. child_batch_wait): no off-loop worker thread or child process group.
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
                   queued, deliveredLog>>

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
                   nextJob, jobAi, jobConn, jobGen, queued, deliveredLog, drainAllowed>>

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
                   nextJob, jobAi, jobConn, jobGen, workerActive, deliveredLog, drainAllowed>>

CancelRequest(j) ==
    /\ engineOpen
    /\ jobState[j] = "running"
    /\ LET c == jobConn[j]
           g == jobGen[j]
           canQueue == ConnActive(c, g) /\ ~replyClaimed[j]
       IN
       /\ jobState' = [jobState EXCEPT ![j] = "cancelled"]
       /\ groupAlive' = [groupAlive EXCEPT ![j] = IF Fault = "leave_group_alive" THEN TRUE ELSE FALSE]
       /\ replyClaimed' = [replyClaimed EXCEPT ![j] = replyClaimed[j] \/ canQueue]
       /\ queued' = IF canQueue THEN queued \cup {<<j, c, g, "cancel">>} ELSE queued
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, workerActive, deliveredLog, drainAllowed>>

CloseConnection(c) ==
    /\ engineOpen
    /\ connOpen[c]
    /\ connOpen' = [connOpen EXCEPT ![c] = FALSE]
    /\ jobState' = [j \in 1..MaxJobs |->
                    IF jobState[j] = "running" /\ jobConn[j] = c
                    THEN "conn_closed" ELSE jobState[j]]
    /\ groupAlive' = [j \in 1..MaxJobs |->
                      IF jobState[j] = "running" /\ jobConn[j] = c
                      THEN (IF Fault = "leave_group_alive" THEN TRUE ELSE FALSE)
                      ELSE groupAlive[j]]
    /\ queued' = IF Fault = "ignore_conn_gen"
                 THEN queued
                 ELSE {q \in queued : q[2] # c}
    /\ UNCHANGED <<engineOpen, connGen, nextGen, aiStopped,
                   nextJob, jobAi, jobConn, jobGen, workerActive, replyClaimed,
                   deliveredLog, drainAllowed>>

StopAi(ai) ==
    /\ engineOpen
    /\ ~aiStopped[ai]
    /\ aiStopped' = [aiStopped EXCEPT ![ai] = TRUE]
    /\ jobState' = [j \in 1..MaxJobs |->
                    IF jobState[j] = "running" /\ jobAi[j] = ai
                    THEN "ai_stopped" ELSE jobState[j]]
    /\ groupAlive' = [j \in 1..MaxJobs |->
                      IF jobState[j] = "running" /\ jobAi[j] = ai
                      THEN FALSE ELSE groupAlive[j]]
    /\ LET newStops == {<<j, jobConn[j], jobGen[j], "stop">> :
                        j \in {k \in 1..MaxJobs :
                               /\ jobState[k] = "running"
                               /\ jobAi[k] = ai
                               /\ ConnActive(jobConn[k], jobGen[k])
                               /\ ~replyClaimed[k]}}
       IN
       /\ replyClaimed' = [j \in 1..MaxJobs |->
                           IF jobState[j] = "running" /\ jobAi[j] = ai /\ ConnActive(jobConn[j], jobGen[j])
                           THEN TRUE ELSE replyClaimed[j]]
       /\ queued' = queued \cup newStops
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen,
                   nextJob, jobAi, jobConn, jobGen, workerActive, deliveredLog, drainAllowed>>

ResumeAi(ai) ==
    /\ engineOpen
    /\ aiStopped[ai]
    /\ aiStopped' = [aiStopped EXCEPT ![ai] = FALSE]
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen,
                   nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
                   workerActive, replyClaimed, queued, deliveredLog, drainAllowed>>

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
                   workerActive, replyClaimed, drainAllowed>>

RequestDrain ==
    /\ engineOpen
    /\ drainAllowed' = (~AnyRunning /\ ~AnyWorkerActive /\ queued = {})
    /\ UNCHANGED <<engineOpen, connOpen, connGen, nextGen, aiStopped,
                   nextJob, jobState, jobAi, jobConn, jobGen, groupAlive,
                   workerActive, replyClaimed, queued, deliveredLog>>

EngineClose ==
    /\ engineOpen
    /\ engineOpen' = FALSE
    /\ connOpen' = [c \in ConnSlots |-> FALSE]
    /\ jobState' = [j \in 1..MaxJobs |->
                    IF jobState[j] = "running" THEN "engine_closed" ELSE jobState[j]]
    /\ groupAlive' = [j \in 1..MaxJobs |-> FALSE]
    /\ workerActive' = [j \in 1..MaxJobs |-> FALSE]
    /\ queued' = {}
    /\ UNCHANGED <<connGen, nextGen, aiStopped, nextJob, jobAi, jobConn, jobGen,
                   replyClaimed, deliveredLog, drainAllowed>>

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

AtMostOneReplyPerRequest ==
    \A j \in 1..MaxJobs : Cardinality({e \in deliveredLog : e[1] = j}) <= 1

NoReplyToWrongGeneration ==
    \A e \in deliveredLog : e[3] = e[4]

NoGroupAliveWhenTerminal ==
    \A j \in 1..MaxJobs : jobState[j] \notin {"unused", "running"} => ~groupAlive[j]

StoppedAiHasNoRunningJobs ==
    \A ai \in Ais : aiStopped[ai] =>
        (\A j \in 1..MaxJobs : jobAi[j] = ai => (jobState[j] # "running" /\ ~groupAlive[j]))

DrainNeverCutsRunningWork ==
    drainAllowed => (~AnyRunning /\ ~AnyWorkerActive /\ queued = {})

CloseTerminatesCleanly ==
    ~engineOpen => ((\A j \in 1..MaxJobs : jobState[j] # "running" /\ ~groupAlive[j] /\ ~workerActive[j]) /\ queued = {})
=============================================================================
