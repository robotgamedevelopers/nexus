------------------------- MODULE AppStoreCompactionTrace -------------------------
(* Trace validation: binds AppStoreCompaction.tla to a seeded run of the real C++ Store, Journal and Compaction over
   MemFs in app/store/tests/store_compaction_walk.cpp. Each record names the model action the code took; an observed
   record carries the code's own state after it, read from the Store and from the files. *)
EXTENDS AppStoreCompaction, AppStoreCompactionTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "open"           -> Open
      [] r.op = "commit"         -> Commit
      [] r.op = "begin"          -> Begin /\ nextJob = r.job
      [] r.op = "build_start"    -> BuildStart(r.job)
      [] r.op = "build_fail"     -> BuildFail(r.job)
      [] r.op = "build_rename"   -> BuildRename(r.job)
      [] r.op = "build_sync"     -> BuildSync(r.job, r.ok)
      [] r.op = "build_copy"     -> BuildCopy(r.job)
      [] r.op = "abandon"        -> Abandon(r.job)
      [] r.op = "finish_unbuilt" -> FinishUnbuilt
      [] r.op = "pub_append"     -> PubAppend(r.ok)
      [] r.op = "pub_dropfloor"  -> PubDropFloor(r.ok)
      [] r.op = "pub_swap"       -> PubSwap(r.ok)
      [] r.op = "pub_floor"      -> PubFloor(r.ok)
      \* What the crash kept is read back from the files: the step is the crash that kept exactly that.
      [] r.op = "crash"          -> Crash /\ snap'.seq = r.snap /\ log' = r.log /\ floor'.seq = r.floor
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.up = up
        /\ r.failed = failed
        /\ r.mem = mem
        /\ r.acked = acked
        /\ r.snap = snap.seq
        /\ r.log = log
        /\ r.floor = floor.seq
        /\ r.phase = CurPhase
\* A record no step of the model can take leaves TraceNext with no successor: TLC reports the deadlock, and fails.
=============================================================================
