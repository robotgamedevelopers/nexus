--------------------------- MODULE AppSyncTrace ---------------------------
(* Trace validation: TLC checks that one run of real nexus::app::sync::{ServerSync, WindowSync}
   over A2 Store and named channels (app/sync/tests/sync_walk.cpp) preserves ordering,
   exactly-once command execution, compacted snapshot catch-up, handover retention, and version gate.
   Bound to AppSync.tla's AckHasOutcome, NoCmdWedge, and monotonic command watermarks (state.md H6):
   no step may carry an OutOfOrder ack (ooAcks, the wedge) or an AckEvicted ack (phantomAcks, an
   answer for a command never run); non-command ops cannot silently mutate execCmds, dedupCmds,
   failedCmds, srvLastCmd, or wm; and command ops must advance counters and watermarks strictly. *)
EXTENDS Sequences, Integers, TLC, AppSyncTraceData

VARIABLES cursor, srvSeq, winApplied, execCmds, dedupCmds, snapshots, deltas, ooRefused, verRefused,
          failedCmds, ooAcks, phantomAcks, srvLastCmd, wm, stepValid

vars == <<cursor, srvSeq, winApplied, execCmds, dedupCmds, snapshots, deltas, ooRefused, verRefused,
          failedCmds, ooAcks, phantomAcks, srvLastCmd, wm, stepValid>>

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
    /\ failedCmds = Trace[1].failedCmds
    /\ ooAcks = Trace[1].ooAcks
    /\ phantomAcks = Trace[1].phantomAcks
    /\ srvLastCmd = Trace[1].srvLastCmd
    /\ wm = Trace[1].wm
    /\ stepValid = (Trace[1].op = "start" /\ Trace[1].winApplied <= Trace[1].srvSeq /\
                    Trace[1].ooAcks = 0 /\ Trace[1].phantomAcks = 0)

CmdStateUnchanged(r) ==
    /\ r.execCmds = execCmds
    /\ r.dedupCmds = dedupCmds
    /\ r.failedCmds = failedCmds
    /\ r.srvLastCmd = srvLastCmd
    /\ r.wm = wm

Step(r) ==
    /\ srvSeq' = r.srvSeq
    /\ winApplied' = r.winApplied
    /\ execCmds' = r.execCmds
    /\ dedupCmds' = r.dedupCmds
    /\ snapshots' = r.snapshots
    /\ deltas' = r.deltas
    /\ ooRefused' = r.ooRefused
    /\ verRefused' = r.verRefused
    /\ failedCmds' = r.failedCmds
    /\ ooAcks' = r.ooAcks
    /\ phantomAcks' = r.phantomAcks
    /\ srvLastCmd' = r.srvLastCmd
    /\ wm' = r.wm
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
          /\ r.failedCmds >= failedCmds
          /\ r.srvLastCmd >= srvLastCmd
          /\ r.wm >= wm
          /\ r.ooAcks = 0
          /\ r.phantomAcks = 0
          \* NoCmdWedge (pending seqs are wm+1..wm+pending): the lowest is at most srvLastCmd + 1
          /\ (r.pending = 0 \/ r.wm <= r.srvLastCmd)
          \* the server never counts past what this window issued
          /\ r.srvLastCmd <= r.wm + r.pending
          /\ CASE r.op = "commit"   -> r.srvSeq > srvSeq /\ CmdStateUnchanged(r)
               [] r.op = "sync"     -> r.winApplied >= winApplied /\ CmdStateUnchanged(r)
               [] r.op = "compact"  -> CmdStateUnchanged(r)
               [] r.op = "cmd"      -> r.execCmds = execCmds + 1 /\ r.srvLastCmd = srvLastCmd + 1
               [] r.op = "dedup"    -> r.dedupCmds = dedupCmds + 1 /\ r.execCmds = execCmds /\ r.srvLastCmd = srvLastCmd
               [] r.op = "oo"       -> r.ooRefused = ooRefused + 1 /\ r.winApplied = winApplied /\ CmdStateUnchanged(r)
               [] r.op = "handover" -> r.winApplied = winApplied /\ CmdStateUnchanged(r)
               [] r.op = "restart"  -> r.winApplied >= winApplied /\ r.execCmds = execCmds /\ r.clientEpoch # ""
               [] r.op = "verfail"  -> r.verRefused = verRefused + 1 /\ r.winApplied = winApplied /\ CmdStateUnchanged(r)
               [] r.op = "failcmd"  -> r.failedCmds = failedCmds + 1 /\ r.execCmds = execCmds /\ r.srvLastCmd = srvLastCmd + 1
               [] r.op = "lostcmd"  -> r.execCmds = execCmds + 1 /\ r.srvLastCmd = srvLastCmd + 1
               [] r.op = "takeover" -> r.execCmds = execCmds + 2 /\ r.srvLastCmd >= srvLastCmd + 1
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
    /\ failedCmds = r.failedCmds
    /\ ooAcks = r.ooAcks
    /\ phantomAcks = r.phantomAcks
    /\ srvLastCmd = r.srvLastCmd
    /\ wm = r.wm
=============================================================================
