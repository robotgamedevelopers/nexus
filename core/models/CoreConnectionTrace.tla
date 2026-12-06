---------------------------- MODULE CoreConnectionTrace ----------------------------
(* Trace validation: TLC checks that one run of the real nexus::core::link::Session
 * (core/tests/link_walk.cpp) satisfies CoreConnection's safety invariants across
 * writes, packet loss/reorder, endpoint roaming, Tailscale-style UDP outages,
 * replay injection, and tampered-packet forgery (--faulty-noauth rejected). *)
EXTENDS Sequences, Integers, TLC, CoreConnectionTraceData

VARIABLES cursor, txSeq, txState, ackState, rxHigh, peer, roams, authDrops, replayDrops, delivered, outage, stepValid

vars == <<cursor, txSeq, txState, ackState, rxHigh, peer, roams, authDrops, replayDrops, delivered, outage, stepValid>>

Init ==
    /\ cursor = 1
    /\ txSeq = Trace[1].txSeq
    /\ txState = Trace[1].txState
    /\ ackState = Trace[1].ackState
    /\ rxHigh = Trace[1].rxHigh
    /\ peer = Trace[1].peer
    /\ roams = Trace[1].roams
    /\ authDrops = Trace[1].authDrops
    /\ replayDrops = Trace[1].replayDrops
    /\ delivered = Trace[1].delivered
    /\ outage = Trace[1].outage
    /\ stepValid = (Trace[1].op = "start" /\ Trace[1].txSeq = 0 /\ Trace[1].delivered = 0)

Step(r) ==
    /\ txSeq' = r.txSeq
    /\ txState' = r.txState
    /\ ackState' = r.ackState
    /\ rxHigh' = r.rxHigh
    /\ peer' = r.peer
    /\ roams' = r.roams
    /\ authDrops' = r.authDrops
    /\ replayDrops' = r.replayDrops
    /\ delivered' = r.delivered
    /\ outage' = r.outage
    /\ stepValid' =
        ( /\ r.txSeq >= txSeq
          /\ r.rxHigh >= rxHigh
          /\ r.txState >= txState
          /\ r.ackState >= ackState
          /\ r.ackState <= r.txState
          /\ r.delivered >= delivered
          /\ r.roams >= roams
          /\ r.authDrops >= authDrops
          /\ r.replayDrops >= replayDrops
          /\ CASE r.op = "write"      -> r.txState > txState
               [] r.op = "sync"       -> r.delivered >= delivered /\ r.txSeq >= txSeq
               [] r.op = "roam"       -> r.peer # peer /\ r.roams = roams + 1 /\ r.authDrops = authDrops
               [] r.op = "outage"     -> r.outage = TRUE /\ r.txState >= txState /\ r.delivered >= delivered
               [] r.op = "resume"     -> r.outage = FALSE /\ r.txState >= txState /\ r.delivered >= delivered
               [] r.op = "authdrop"   -> r.authDrops = authDrops + 1 /\ r.peer = peer /\ r.roams = roams /\ r.delivered = delivered
               [] r.op = "replaydrop" -> r.replayDrops = replayDrops + 1 /\ r.peer = peer /\ r.roams = roams /\ r.delivered = delivered
               [] OTHER               -> FALSE )

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

Matches ==
    LET r == Trace[cursor] IN
    /\ stepValid
    /\ txSeq = r.txSeq
    /\ txState = r.txState
    /\ ackState = r.ackState
    /\ rxHigh = r.rxHigh
    /\ peer = r.peer
    /\ roams = r.roams
    /\ authDrops = r.authDrops
    /\ replayDrops = r.replayDrops
    /\ delivered = r.delivered
    /\ outage = r.outage
=============================================================================
