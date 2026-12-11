---------------------------- MODULE ReserveTrace ----------------------------
\* A walk of the C++ ledger (tests/model/reserve_walk.cpp driving tools/reserve/reserve.cpp transition and the
\* job-slot lifecycle) replayed in Reserve.tla: each row's step taken by the model's action, and the ledger + job
\* state after it matching the model's.
EXTENDS Reserve, ReserveTraceData, Sequences
VARIABLE row
traceVars == <<vars, row>>

Do(t) == CASE t.op = "acquire"            -> IF ENABLED Acquire(t.o, t.n) THEN Acquire(t.o, t.n) ELSE UNCHANGED vars
           [] t.op = "acquire_exclusive"  -> IF ENABLED AcquireExclusive(t.o) THEN AcquireExclusive(t.o) ELSE UNCHANGED vars
           [] t.op = "busy"               -> IF ENABLED Busy(t.o, t.n) THEN Busy(t.o, t.n) ELSE UNCHANGED vars
           [] t.op = "renew"              -> IF ENABLED Renew(t.o) THEN Renew(t.o) ELSE UNCHANGED vars
           [] t.op = "release"            -> IF ENABLED Release(t.o) THEN Release(t.o) ELSE UNCHANGED vars
           [] t.op = "set_capacity"       -> IF ENABLED SetCapacity(t.c) THEN SetCapacity(t.c) ELSE UNCHANGED vars
           [] t.op = "job_start"          -> IF ENABLED JobStart(t.o, t.n) THEN JobStart(t.o, t.n) ELSE UNCHANGED vars
           [] t.op = "job_start_exclusive"-> IF ENABLED JobStartExclusive(t.o) THEN JobStartExclusive(t.o) ELSE UNCHANGED vars
           [] t.op = "job_renew"          -> IF ENABLED JobRenew(t.o) THEN JobRenew(t.o) ELSE UNCHANGED vars
           [] t.op = "job_enter_drain"    -> IF ENABLED JobEnterDrain(t.o) THEN JobEnterDrain(t.o) ELSE UNCHANGED vars
           [] t.op = "job_finish"         -> IF ENABLED JobFinish(t.o) THEN JobFinish(t.o) ELSE UNCHANGED vars
           [] t.op = "job_lease_expired"  -> IF ENABLED JobLeaseExpired(t.o) THEN JobLeaseExpired(t.o) ELSE UNCHANGED vars
           [] t.op = "helper_crash"       -> IF ENABLED HelperCrash(t.o) THEN HelperCrash(t.o) ELSE UNCHANGED vars
           [] t.op = "watchdog_kill"      -> IF ENABLED WatchdogKill(t.o) THEN WatchdogKill(t.o) ELSE UNCHANGED vars
           [] t.op = "expire"             -> IF ENABLED Expire(t.o) THEN Expire(t.o) ELSE UNCHANGED vars

TraceInit == Init /\ row = 1
TraceStep == IF row < Len(Trace) THEN /\ row' = row + 1 /\ Do(Trace[row + 1])
             ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceStep]_traceVars

TraceMatches == /\ held = Trace[row].held
                /\ excl = Trace[row].excl
                /\ job  = Trace[row].job
                /\ proc = Trace[row].proc
                /\ cap  = Trace[row].cap
                /\ said = Trace[row].said
=============================================================================
