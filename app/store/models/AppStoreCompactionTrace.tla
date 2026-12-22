------------------------- MODULE AppStoreCompactionTrace -------------------------
(* Trace validation: binds AppStoreCompaction.tla to a seeded run of the real C++ Store, Journal and Compaction over
   MemFs in app/store/tests/store_compaction_walk.cpp. Each record names the model action the code took; an observed
   record carries the code's own state after it, read from the Store and from the files. *)
EXTENDS AppStoreCompaction, AppStoreCompactionTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "open"          -> Open
      [] r.op = "commit"        -> Commit
      [] r.op = "begin"         -> Begin /\ nextJob = r.job
      [] r.op = "build_start"   -> BuildStart(r.job)
      [] r.op = "build_end"     -> BuildEnd(r.job, r.ok)
      [] r.op = "abandon"       -> Abandon(r.job)
      [] r.op = "finish_unbuilt" -> FinishUnbuilt
      [] r.op = "pub_snapshot"  -> PubSnapshot
      [] r.op = "pub_lognew"    -> PubLogNew
      [] r.op = "pub_swap"      -> PubSwap
      [] r.op = "pub_floor"     -> PubFloor
      [] r.op = "crash"         -> Crash
      [] OTHER                  -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == LET r == Trace[cursor] IN
    r.observed =>
        /\ r.up = up
        /\ r.mem = mem
        /\ r.acked = acked
        /\ r.snap = snap.seq
        /\ r.log = log
        /\ r.floor = floor.seq
        /\ r.phase = CurPhase
\* A record no step of the model can take leaves TraceNext with no successor: TLC reports the deadlock, and fails.
=============================================================================
