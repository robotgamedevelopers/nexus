------------------------ MODULE EngineAsyncJobsTrace ------------------------
EXTENDS EngineAsyncJobs, EngineAsyncJobsTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

PlainStep(r) ==
    CASE r.op = "open_conn"       -> OpenConnection(r.conn)
      [] r.op = "close_conn"      -> CloseConnection(r.conn)
      [] r.op = "submit"          -> Submit(r.ai, r.conn)
      [] r.op = "submit_wait"     -> SubmitWait(r.ai, r.conn)
      [] r.op = "worker_finish"   -> WorkerFinish(r.job)
      [] r.op = "worker_fail"     -> WorkerFail(r.job)
      [] r.op = "abort_silent"    -> AbortSilent(r.job)
      [] r.op = "deadline_expire" -> DeadlineExpire(r.job)
      [] r.op = "cancel_req"      -> CancelRequest(r.job)
      [] r.op = "stop_ai"         -> StopAi(r.ai)
      [] r.op = "resume_ai"       -> ResumeAi(r.ai)
      [] r.op = "deliver"         -> DeliverReply(<<r.job, r.conn, r.gen, r.kind>>)
      [] r.op = "drain_check"     -> RequestDrain
      [] r.op = "engine_close"    -> EngineClose
      [] OTHER                    -> FALSE
Step(r) ==
    CASE r.op = "submit_step" -> SubmitStep(r.ai, r.conn)
      [] r.op = "cancel_step" -> CancelStep(r.job)
      [] OTHER                -> PlainStep(r) /\ UNCHANGED follows

TraceInit == Init /\ cursor = 1

\* Stutters ONLY after reaching the end of Trace (cursor = Len(Trace)).
\* Never run with -deadlock: any disabled step at cursor < Len(Trace) deadlocks immediately.
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
    /\ engineOpen = r.engineOpen
    /\ nextGen = r.nextGen
    /\ nextJob = r.nextJob
    /\ drainAllowed = r.drainAllowed
    /\ Cardinality(queued) = r.queuedCount
    /\ Cardinality(deliveredLog) = r.deliveredCount
    /\ waiting = r.waiting
    /\ \A c \in ConnSlots :
        /\ connOpen[c] = r.connOpen[c]
        /\ connGen[c] = r.connGen[c]
    /\ \A j \in 1..MaxJobs :
        /\ jobState[j] = r.jobState[j]
        /\ groupAlive[j] = r.groupAlive[j]
        /\ workerActive[j] = r.workerActive[j]
=============================================================================
