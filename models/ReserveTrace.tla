---------------------------- MODULE ReserveTrace ----------------------------
\* A walk of the C++ ledger (tests/model/reserve_walk.cpp driving tools/reserve/reserve.cpp transition and the
\* real tools/reserve/run.cpp run_project_loop) replayed in Reserve.tla: each row's step taken strictly by the
\* model's action (no silent skip on disabled steps; a step the spec cannot take is a deadlock), and the ledger +
\* job state after it matching the model's.
EXTENDS Reserve, ReserveTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

Do(t) == CASE t.op = "acquire"             -> Acquire(t.o, t.n)
           [] t.op = "acquire_exclusive"   -> AcquireExclusive(t.o)
           [] t.op = "busy"                -> Busy(t.o, t.n)
           [] t.op = "renew"               -> Renew(t.o)
           [] t.op = "release"             -> Release(t.o)
           [] t.op = "set_capacity"        -> SetCapacity(t.c)
           [] t.op = "job_start"           -> JobStart(t.o, t.n)
           [] t.op = "job_start_exclusive" -> JobStartExclusive(t.o)
           [] t.op = "job_renew"           -> JobRenew(t.o)
           [] t.op = "job_enter_drain"     -> JobEnterDrain(t.o)
           [] t.op = "job_finish"          -> JobFinish(t.o)
           [] t.op = "job_lease_expired"   -> JobLeaseExpired(t.o)
           [] t.op = "helper_crash"        -> HelperCrash(t.o)
           [] t.op = "watchdog_kill"       -> WatchdogKill(t.o)
           [] t.op = "expire"              -> Expire(t.o)
           [] OTHER                        -> FALSE

TraceInit == Init /\ row = 1

TraceNext ==
    /\ row < Len(Trace)
    /\ row' = row + 1
    /\ Do(Trace[row + 1])

\* End of the trace: stutter, so that a trace read to its end is no deadlock.
Done == row = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TraceMatches == /\ held = Trace[row].held
                /\ excl = Trace[row].excl
                /\ job  = Trace[row].job
                /\ proc = Trace[row].proc
                /\ cap  = Trace[row].cap
                /\ said = Trace[row].said
=============================================================================
