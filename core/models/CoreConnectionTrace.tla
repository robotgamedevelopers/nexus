---------------------------- MODULE CoreConnectionTrace ----------------------------
(* Trace validation: TLC checks that one run of the real nexus::core::link::Session
 * (core/tests/link_walk.cpp) satisfies CoreConnection's safety invariants across
 * writes, packet loss/reorder, endpoint roaming, Tailscale-style UDP outages,
 * replay injection, and tampered-packet forgery (--faulty-noauth rejected).
 * A "replay" record is the code given a packet it was already given, unchanged: NoReplayAccepted holds only if the
 * code dropped it as a replay (replayDrops + 1) and accepted nothing (rxAccepted, its count of packets taken in, and
 * delivered, rxHigh, peer and roams unchanged). core_tlc_connection_trace_mut_replay runs the walk on link code
 * with the replay check planted open (NEXUS_CORE_FAULT_ACCEPT_REPLAY) and must find it violated. *)
EXTENDS Sequences, Integers, TLC, CoreConnectionTraceData

VARIABLES cursor, txSeq, txState, ackState, rxHigh, peer, roams, authDrops, replayDrops, rxAccepted, delivered, outage,
          stepValid, replaySafe, authSafe

vars == <<cursor, txSeq, txState, ackState, rxHigh, peer, roams, authDrops, replayDrops, rxAccepted, delivered, outage,
          stepValid, replaySafe, authSafe>>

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
    /\ rxAccepted = Trace[1].rxAccepted
    /\ delivered = Trace[1].delivered
    /\ outage = Trace[1].outage
    \* A sender starts at its first epoch's base (epoch << counter bits, CoreLinkEpoch.tla), with nothing sent yet.
    /\ stepValid = (Trace[1].op = "start" /\ Trace[1].txSeq >= 0 /\ Trace[1].delivered = 0)
    /\ replaySafe = TRUE
    /\ authSafe = TRUE

Step(r) ==
    /\ txSeq' = r.txSeq
    /\ txState' = r.txState
    /\ ackState' = r.ackState
    /\ rxHigh' = r.rxHigh
    /\ peer' = r.peer
    /\ roams' = r.roams
    /\ authDrops' = r.authDrops
    /\ replayDrops' = r.replayDrops
    /\ rxAccepted' = r.rxAccepted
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
          /\ r.rxAccepted >= rxAccepted
          /\ CASE r.op = "write"      -> r.txState > txState
               [] r.op = "sync"       -> r.delivered >= delivered /\ r.txSeq >= txSeq
               [] r.op = "roam"       -> r.peer # peer /\ r.roams = roams + 1 /\ r.authDrops = authDrops
               [] r.op = "outage"     -> r.outage = TRUE /\ r.txState >= txState /\ r.delivered >= delivered
               [] r.op = "resume"     -> r.outage = FALSE /\ r.txState >= txState /\ r.delivered >= delivered
               [] r.op = "authdrop"   -> TRUE  \* what the code did with it is AllPacketsAuthenticated's to judge
               [] r.op = "replay"     -> TRUE  \* what the code did with it is NoReplayAccepted's to judge
               [] OTHER               -> FALSE )
    /\ replaySafe' =
        ( r.op = "replay" =>
              /\ r.replayDrops = replayDrops + 1
              /\ r.rxAccepted = rxAccepted
              /\ r.authDrops = authDrops
              /\ r.delivered = delivered
              /\ r.rxHigh = rxHigh
              /\ r.peer = peer
              /\ r.roams = roams )
    /\ authSafe' =
        ( r.op = "authdrop" =>
              /\ r.authDrops = authDrops + 1
              /\ r.peer = peer
              /\ r.roams = roams
              /\ r.delivered = delivered
              /\ r.rxAccepted = rxAccepted )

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
    /\ rxAccepted = r.rxAccepted
    /\ delivered = r.delivered
    /\ outage = r.outage

\* A packet the code was already given is never taken in again: CoreConnection's NoReplayAccepted, on the code.
NoReplayAccepted == replaySafe

\* A forged or tampered packet is never accepted: CoreConnection's auth check on the code.
AllPacketsAuthenticated == authSafe
=============================================================================
