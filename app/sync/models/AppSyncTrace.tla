--------------------------- MODULE AppSyncTrace ---------------------------
(* Trace validation: TLC checks that one run of real nexus::app::sync::{ServerSync, WindowSync}
   over A2 Store and named channels (app/sync/tests/sync_walk.cpp) preserves ordering,
   exactly-once command execution, compacted snapshot catch-up, handover retention, and version gate.
   Bound to AppSync.tla's AckHasOutcome and NoCmdWedge: no step may carry an OutOfOrder ack
   (ooAcks, the wedge) or an AckEvicted ack (phantomAcks, an answer for a command never run);
   "failcmd" is a command whose transaction failed (definite Failed, nothing ran, next one runs),
   "lostcmd" one lost in an outage across a restart without handover (it runs exactly once), and
   "takeover" another epoch of the same client_id superseding this window's record, then this
   window's next command reaching the server before its hello (both run, once each).

   Each record also carries the model's command state read off the code: srvLastCmd
   (ServerSync::client_last_cmd_seq), wm (the window's acked watermark, Min(winPendingCmds) - 1 or
   winNextCmd) and pending (|winPendingCmds|). Every record is taken after the link is pumped
   quiet, with the hello in, so AppSync's NoCmdWedge and its srvLastCmd <= winNextCmd are checked
   on the real state at every step. The walk's unreported-ack bound is about two acks: heldPeak (the
   most acks the server held at any tick since the last record) is checked against it, as
   AppSync's AcksBounded, and "ackdrop" (four commands at once) must drop the link at it. *)
EXTENDS Sequences, Integers, TLC, AppSyncTraceData

VARIABLES cursor, srvSeq, winApplied, execCmds, dedupCmds, snapshots, deltas, ooRefused, verRefused,
          failedCmds, ooAcks, phantomAcks, ackDrops, stepValid

vars == <<cursor, srvSeq, winApplied, execCmds, dedupCmds, snapshots, deltas, ooRefused, verRefused,
          failedCmds, ooAcks, phantomAcks, ackDrops, stepValid>>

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
    /\ ackDrops = Trace[1].ackDrops
    /\ stepValid = (Trace[1].op = "start" /\ Trace[1].winApplied <= Trace[1].srvSeq /\
                    Trace[1].ooAcks = 0 /\ Trace[1].phantomAcks = 0 /\ Trace[1].drainedAcks = 0)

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
    /\ ackDrops' = r.ackDrops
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
          /\ r.ooAcks = 0
          /\ r.phantomAcks = 0
          \* A record whose outcomes were all delivered keeps none of them (row 3.9: with no count cap
          \* on records, a drained one holds only its last seq; AppSync's Drained / EvictRecord)
          /\ r.drainedAcks = 0
          \* NoCmdWedge (pending seqs are wm+1..wm+pending): the lowest is at most srvLastCmd + 1
          /\ (r.pending = 0 \/ r.wm <= r.srvLastCmd)
          \* the server never counts past what this window issued
          /\ r.srvLastCmd <= r.wm + r.pending
          \* AcksBounded: at every server tick the acks held above the window's reported watermark
          \* stay within the bound plus the one command that crosses it
          /\ r.heldPeak <= r.ackMax + 1
          /\ r.ackDrops >= ackDrops
          /\ CASE r.op = "commit"   -> r.srvSeq > srvSeq
               [] r.op = "sync"     -> r.winApplied >= winApplied
               [] r.op = "compact"  -> TRUE
               [] r.op = "cmd"      -> r.execCmds >= execCmds
               [] r.op = "dedup"    -> r.dedupCmds = dedupCmds + 1 /\ r.execCmds = execCmds
               [] r.op = "oo"       -> r.ooRefused = ooRefused + 1 /\ r.winApplied = winApplied
               [] r.op = "handover" -> r.winApplied = winApplied
               [] r.op = "restart"  -> r.winApplied >= winApplied /\ r.execCmds = execCmds /\ r.clientEpoch # ""
               [] r.op = "verfail"  -> r.verRefused = verRefused + 1 /\ r.winApplied = winApplied
               [] r.op = "failcmd"  -> r.failedCmds = failedCmds + 1 /\ r.execCmds = execCmds
               [] r.op = "lostcmd"  -> r.execCmds = execCmds + 1
               [] r.op = "takeover" -> r.execCmds = execCmds + 2
               \* four commands at once cross the bound: the link drops, each runs once and is answered
               [] r.op = "ackdrop"  -> r.ackDrops > ackDrops /\ r.execCmds = execCmds + 4 /\ r.pending = 0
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
    \* a whole walk (not the one-step faulty ones) reaches the ack bound at least once
    /\ (cursor = Len(Trace) /\ Len(Trace) > 20) => ackDrops >= 1
=============================================================================
