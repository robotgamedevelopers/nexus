---------------------------- MODULE AppEdgesTrace ----------------------------
EXTENDS AppEdges, AppEdgesTraceData, TLC

VARIABLE cursor, lastAudit
allVars == <<cursor, lastAudit, vars>>

Step(r) ==
    CASE r.op = "git_clone"     -> GitClone(r.c, r.r, r.m, r.pq)
      [] r.op = "git_push"      -> GitPush(r.c, r.r, r.g, r.pq)
      [] r.op = "git_fetch"     -> GitFetch(r.c, r.r, r.pq)
      [] r.op = "forge_create"  -> ForgeCreatePr(r.h, r.pq)
      [] r.op = "forge_ci"      -> ForgeCheckCi(r.h, r.gr, r.pq)
      [] r.op = "forge_head"    -> ForgeUpdateHead(r.h)
      [] r.op = "forge_merge"   -> ForgeMergePr(r.h, r.pq)
      [] r.op = "forge_reset"   -> ForgeReset
      [] r.op = "bench_acq"     -> BenchAcquire(r.slots)
      [] r.op = "bench_rel"     -> BenchRelease
      [] r.op = "bench_start"   -> BenchStart(r.pq)
      [] r.op = "bench_finish"  -> BenchFinish(r.pathsOk)
      [] r.op = "play_run"      -> PlayRun(r.pid, r.ck, r.pq)
      [] r.op = "play_cancel"   -> PlayCancel(r.pid)
      [] OTHER                  -> FALSE

TraceInit == Init /\ cursor = 1 /\ lastAudit = 0
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ lastAudit' = Trace[cursor].auditLen
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    /\ prState = r.prState
    /\ prHead = r.prHead
    /\ ciHead = r.ciHead
    /\ ciGreen = r.ciGreen
    /\ resFree = r.resFree
    /\ benchReserved = r.benchReserved
    /\ benchActive = r.benchActive
    /\ benchResult = r.benchResult
    /\ playState = r.playState
    /\ r.auditLen >= lastAudit
=============================================================================
