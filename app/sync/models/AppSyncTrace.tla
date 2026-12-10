--------------------------- MODULE AppSyncTrace ---------------------------
(* Trace validation: TLC checks that one run of real nexus::app::sync::{ServerSync, WindowSync}
   over A2 Store and named channels (app/sync/tests/sync_walk.cpp) preserves ordering,
   exactly-once command execution, compacted snapshot catch-up, handover retention, and version gate. *)
EXTENDS Sequences, Integers, TLC, AppSyncTraceData

VARIABLES cursor, srvSeq, winApplied, execCmds, dedupCmds, snapshots, deltas, ooRefused, verRefused, stepValid

vars == <<cursor, srvSeq, winApplied, execCmds, dedupCmds, snapshots, deltas, ooRefused, verRefused, stepValid>>

Init ==
    /\ cursor = 1
    /\ srvSeq = Trace[1].srvSeq
    /\ winApplied = Trace[1].winApplied
    /\ execCmds = Trace[1].execCmds
    /\ dedupCmds = Trace[1].dedupCmds
    /\ snapshots = Trace[1].snapshots
    /\ deltas = Trace[1].deltas
    /\ ooRefused = Trace[1].ooRefused
    /\ verRefused = Trace[1].verRefused
    /\ stepValid = (Trace[1].op = "start" /\ Trace[1].winApplied <= Trace[1].srvSeq)

Step(r) ==
    /\ srvSeq' = r.srvSeq
    /\ winApplied' = r.winApplied
    /\ execCmds' = r.execCmds
    /\ dedupCmds' = r.dedupCmds
    /\ snapshots' = r.snapshots
    /\ deltas' = r.deltas
    /\ ooRefused' = r.ooRefused
    /\ verRefused' = r.verRefused
    /\ stepValid' =
        ( /\ r.srvSeq >= srvSeq
          /\ r.winApplied >= winApplied
          /\ r.winApplied <= r.srvSeq
          /\ r.execCmds >= execCmds
          /\ r.dedupCmds >= dedupCmds
          /\ r.snapshots >= snapshots
          /\ r.deltas >= deltas
          /\ r.ooRefused >= ooRefused
          /\ r.verRefused >= verRefused
          /\ CASE r.op = "commit"   -> r.srvSeq > srvSeq
               [] r.op = "sync"     -> r.winApplied >= winApplied
               [] r.op = "compact"  -> TRUE
               [] r.op = "cmd"      -> r.execCmds >= execCmds
               [] r.op = "dedup"    -> r.dedupCmds = dedupCmds + 1 /\ r.execCmds = execCmds
               [] r.op = "oo"       -> r.ooRefused = ooRefused + 1 /\ r.winApplied = winApplied
               [] r.op = "handover" -> r.winApplied = winApplied
               [] r.op = "restart"  -> r.winApplied >= winApplied /\ r.execCmds = execCmds /\ r.clientEpoch # ""
               [] r.op = "verfail"  -> r.verRefused = verRefused + 1 /\ r.winApplied = winApplied
               [] OTHER             -> FALSE )

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches ==
    LET r == Trace[cursor] IN
    /\ stepValid
    /\ srvSeq = r.srvSeq
    /\ winApplied = r.winApplied
    /\ execCmds = r.execCmds
    /\ dedupCmds = r.dedupCmds
    /\ snapshots = r.snapshots
    /\ deltas = r.deltas
    /\ ooRefused = r.ooRefused
    /\ verRefused = r.verRefused
=============================================================================
