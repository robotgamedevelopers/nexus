---------------------------- MODULE CoreConnection ----------------------------
(* Formal safety and liveness model of nexus core layer 4 (core/link):
 * strict 256-bit post-quantum AEAD keys, monotonic nonces, anti-replay window,
 * authenticated-only roaming & delivery, contiguous ordered channel delivery,
 * ack bounds, and automatic resumption across UDP outages (e.g. Tailscale). *)
EXTENDS Integers, FiniteSets, TLC

CONSTANTS
    Endpoints,   \* client network endpoints (e.g. {"c1", "c2"})
    MaxState,    \* max channel state number (e.g. 2)
    MaxSeq,      \* max sequence number (e.g. 6)
    MaxOutages,  \* max outage cycles per trace (e.g. 1)
    MaxRoams,    \* max endpoint roams (e.g. 1)
    MaxDrops,    \* max packet drops outside outage (e.g. 1)
    Mode         \* "ok" or witness: "noauth", "noreplay", "dropoutage", "noroam", "unordered", "noncereuse", "weakkey",
                 \*  "hold" (an attacker holds back one packet; safety only), "staleroam" ("hold" with the roam
                 \*  rule before audit r2: any packet at or above the last roam moves the peer)

ASSUME MaxState >= 1 /\ MaxSeq >= 4

VARIABLES
    keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
    delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
    roamCount, dropCount, forgeCount, replayCount, pendingC2S, pendingS2C,
    nonceReused, unauthRoam, replayAccepted, unorderedDeliver, sessionDropped,
    held, holdCount, staleRoam

vars == <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
          delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
          roamCount, dropCount, forgeCount, replayCount, pendingC2S, pendingS2C,
          nonceReused, unauthRoam, replayAccepted, unorderedDeliver, sessionDropped,
          held, holdCount, staleRoam>>

TypeOK ==
    /\ keyBits \in {128, 256}
    /\ txState \in 0..MaxState
    /\ clientSeq \in 0..MaxSeq
    /\ serverSeq \in 0..MaxSeq
    /\ clientEp \in Endpoints
    /\ serverPeer \in Endpoints \cup {"none"}
    /\ serverLastRoam \in 0..MaxSeq
    /\ delivered \in 0..MaxState
    /\ ackedState \in 0..MaxState
    /\ rxSeen \subseteq (1..MaxSeq)
    /\ serverNeedAck \in BOOLEAN
    /\ outage \in BOOLEAN
    /\ outagePkts \in 0..1
    /\ outageCount \in 0..MaxOutages
    /\ roamCount \in 0..MaxRoams
    /\ dropCount \in 0..MaxDrops
    /\ forgeCount \in 0..1
    /\ replayCount \in 0..1
    /\ nonceReused \in BOOLEAN
    /\ unauthRoam \in BOOLEAN
    /\ replayAccepted \in BOOLEAN
    /\ unorderedDeliver \in BOOLEAN
    /\ sessionDropped \in BOOLEAN
    /\ held \subseteq [seq: 1..MaxSeq, ep: Endpoints, st: 0..MaxState, auth: BOOLEAN]
    /\ holdCount \in 0..1
    /\ staleRoam \in BOOLEAN

Init ==
    /\ keyBits = IF Mode = "weakkey" THEN 128 ELSE 256
    /\ txState = 0 /\ clientSeq = 0 /\ serverSeq = 0
    /\ clientEp = "c1" /\ serverPeer = "none" /\ serverLastRoam = 0
    /\ delivered = 0 /\ ackedState = 0 /\ rxSeen = {} /\ serverNeedAck = FALSE
    /\ outage = FALSE /\ outagePkts = 0 /\ outageCount = 0 /\ roamCount = 0
    /\ dropCount = 0 /\ forgeCount = 0 /\ replayCount = 0
    /\ pendingC2S = {} /\ pendingS2C = {}
    /\ nonceReused = FALSE /\ unauthRoam = FALSE /\ replayAccepted = FALSE
    /\ unorderedDeliver = FALSE /\ sessionDropped = FALSE
    /\ held = {} /\ holdCount = 0 /\ staleRoam = FALSE

ClientWrite ==
    /\ txState < MaxState /\ txState = ackedState
    /\ txState' = txState + 1
    /\ UNCHANGED <<keyBits, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   roamCount, dropCount, forgeCount, replayCount, pendingC2S, pendingS2C,
                   nonceReused, unauthRoam, replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

ClientRoam ==
    /\ roamCount < MaxRoams
    /\ \E ep \in Endpoints \ {clientEp}:
        /\ clientEp' = ep /\ roamCount' = roamCount + 1
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   dropCount, forgeCount, replayCount, pendingC2S, pendingS2C,
                   nonceReused, unauthRoam, replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

EnterOutage ==
    /\ ~outage /\ outageCount < MaxOutages
    /\ outage' = TRUE /\ outageCount' = outageCount + 1 /\ outagePkts' = 0
    /\ IF Mode = "dropoutage"
       THEN /\ serverPeer' = "none" /\ txState' = 0 /\ delivered' = 0 /\ sessionDropped' = TRUE
       ELSE UNCHANGED <<serverPeer, txState, delivered, sessionDropped>>
    /\ UNCHANGED <<keyBits, clientSeq, serverSeq, clientEp, serverLastRoam, ackedState,
                   rxSeen, serverNeedAck, roamCount, dropCount, forgeCount, replayCount,
                   pendingC2S, pendingS2C, nonceReused, unauthRoam, replayAccepted, unorderedDeliver, held, holdCount, staleRoam>>

LeaveOutage ==
    /\ outage
    /\ outage' = FALSE /\ outagePkts' = 0
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outageCount, roamCount, dropCount,
                   forgeCount, replayCount, pendingC2S, pendingS2C, nonceReused, unauthRoam,
                   replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

SendC2S ==
    /\ (txState > delivered \/ (txState > ackedState /\ clientEp # serverPeer /\ ~serverNeedAck /\ pendingS2C = {}))
    /\ pendingC2S = {}
    /\ (~outage \/ outagePkts = 0)
    /\ clientSeq < MaxSeq
    /\ LET seq == clientSeq + 1
           pkt == [seq |-> seq, ep |-> clientEp, st |-> txState, auth |-> TRUE]
       IN /\ clientSeq' = seq
          /\ outagePkts' = IF outage THEN 1 ELSE outagePkts
          /\ IF ~outage THEN pendingC2S' = {pkt} ELSE UNCHANGED pendingC2S
    /\ UNCHANGED <<keyBits, txState, serverSeq, clientEp, serverPeer, serverLastRoam, delivered, ackedState,
                   rxSeen, serverNeedAck, outage, outageCount, roamCount, dropCount, forgeCount, replayCount,
                   pendingS2C, nonceReused, unauthRoam, replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

WitnessReuseNonce ==
    /\ Mode = "noncereuse" /\ clientSeq > 0 /\ ~outage /\ Cardinality(pendingC2S) < 2
    /\ \E seq \in 1..clientSeq:
        /\ pendingC2S' = pendingC2S \cup {[seq |-> seq, ep |-> clientEp, st |-> txState, auth |-> TRUE]}
        /\ nonceReused' = TRUE
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   roamCount, dropCount, forgeCount, replayCount, pendingS2C, unauthRoam,
                   replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

DropC2S ==
    /\ dropCount < MaxDrops
    /\ \E p \in pendingC2S:
        /\ pendingC2S' = pendingC2S \ {p} /\ dropCount' = dropCount + 1
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   roamCount, forgeCount, replayCount, pendingS2C, nonceReused, unauthRoam,
                   replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

AttackerForge ==
    /\ forgeCount < 1 /\ Cardinality(pendingC2S) < 2
    /\ forgeCount' = forgeCount + 1
    /\ \E ep \in Endpoints \ {clientEp}:
        pendingC2S' = pendingC2S \cup {[seq |-> MaxSeq, ep |-> ep, st |-> delivered, auth |-> FALSE]}
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   roamCount, dropCount, replayCount, pendingS2C, nonceReused, unauthRoam,
                   replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

ReplayAttack ==
    /\ replayCount < 1 /\ ~outage /\ rxSeen # {} /\ Cardinality(pendingC2S) < 2
    /\ replayCount' = replayCount + 1
    /\ \E s \in rxSeen:
        pendingC2S' = pendingC2S \cup {[seq |-> s, ep |-> clientEp, st |-> delivered, auth |-> TRUE]}
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   roamCount, dropCount, forgeCount, pendingS2C, nonceReused, unauthRoam,
                   replayAccepted, unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

\* A sequence above every one the server has taken in.
Newest(seq) == \A x \in rxSeen: seq > x

\* An on-path attacker holds back one authentic packet in flight, then sends it from another address, after the
\* client has sent newer ones (audit r2: before it, that moved the server's peer to the attacker).
\* Enabled in the "hold" check (the rule now, safety only: its state space would cost the liveness check its time
\* cap) and in the "staleroam" witness.
AttackerHold ==
    /\ Mode \in {"hold", "staleroam"}
    /\ holdCount < 1
    /\ \E p \in pendingC2S:
        /\ p.auth
        /\ pendingC2S' = pendingC2S \ {p} /\ held' = {p} /\ holdCount' = 1
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   roamCount, dropCount, forgeCount, replayCount, pendingS2C, nonceReused, unauthRoam,
                   replayAccepted, unorderedDeliver, sessionDropped, staleRoam>>

AttackerRelease ==
    /\ held # {} /\ ~outage /\ Cardinality(pendingC2S) < 2
    /\ \E p \in held, ep \in Endpoints \ {clientEp}:
        /\ \E x \in rxSeen: x > p.seq  \* the server has taken in a newer packet of the client's
        /\ pendingC2S' = pendingC2S \cup {[p EXCEPT !.ep = ep]} /\ held' = {}
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, serverNeedAck, outage, outagePkts, outageCount,
                   roamCount, dropCount, forgeCount, replayCount, pendingS2C, nonceReused, unauthRoam,
                   replayAccepted, unorderedDeliver, sessionDropped, holdCount, staleRoam>>

DeliverC2S ==
    /\ ~outage
    /\ \E p \in pendingC2S:
        /\ pendingC2S' = pendingC2S \ {p}
        /\ IF ~p.auth
           THEN IF Mode = "noauth"
                THEN /\ serverPeer' = p.ep /\ unauthRoam' = TRUE
                     /\ UNCHANGED <<delivered, rxSeen, serverLastRoam, serverNeedAck, replayAccepted, unorderedDeliver, staleRoam>>
                ELSE UNCHANGED <<serverPeer, delivered, rxSeen, serverLastRoam, serverNeedAck, unauthRoam, replayAccepted, unorderedDeliver, staleRoam>>
           ELSE IF p.seq \in rxSeen
                THEN IF Mode = "noreplay"
                     THEN /\ replayAccepted' = TRUE
                          /\ UNCHANGED <<serverPeer, delivered, rxSeen, serverLastRoam, serverNeedAck, unauthRoam, unorderedDeliver, staleRoam>>
                     ELSE UNCHANGED <<serverPeer, delivered, rxSeen, serverLastRoam, serverNeedAck, unauthRoam, replayAccepted, unorderedDeliver, staleRoam>>
                ELSE IF Mode = "noroam" /\ serverPeer # "none" /\ p.ep # serverPeer
                     THEN UNCHANGED <<serverPeer, delivered, rxSeen, serverLastRoam, serverNeedAck, unauthRoam, replayAccepted, unorderedDeliver, staleRoam>>
                     ELSE /\ rxSeen' = rxSeen \cup {p.seq}
                          /\ serverNeedAck' = TRUE
                          \* The peer moves (and the last roam's sequence with it) only to a new address, and only on the
                          \* newest packet taken in (session.cpp, audit r2); "staleroam" is the rule before.
                          /\ IF serverPeer = "none" \/
                                (p.ep # serverPeer /\ p.seq >= serverLastRoam /\ (Newest(p.seq) \/ Mode = "staleroam"))
                             THEN /\ serverPeer' = p.ep /\ serverLastRoam' = p.seq
                                  /\ staleRoam' = (staleRoam \/ (serverPeer # "none" /\ ~Newest(p.seq)))
                             ELSE UNCHANGED <<serverPeer, serverLastRoam, staleRoam>>
                          /\ IF Mode = "unordered" /\ p.st > delivered
                             THEN /\ delivered' = MaxState /\ unorderedDeliver' = TRUE
                             ELSE IF p.st > delivered
                                  THEN /\ delivered' = p.st /\ UNCHANGED unorderedDeliver
                                  ELSE UNCHANGED <<delivered, unorderedDeliver>>
                          /\ UNCHANGED <<unauthRoam, replayAccepted>>
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, ackedState, outage,
                   outagePkts, outageCount, roamCount, dropCount, forgeCount, replayCount,
                   pendingS2C, nonceReused, sessionDropped, held, holdCount>>

SendS2C ==
    /\ ~outage /\ serverPeer # "none" /\ serverNeedAck /\ pendingS2C = {} /\ serverSeq < MaxSeq
    /\ LET seq == serverSeq + 1
       IN /\ serverSeq' = seq
          /\ serverNeedAck' = FALSE
          /\ pendingS2C' = {[seq |-> seq, ack |-> delivered, ep |-> serverPeer, auth |-> TRUE]}
    /\ UNCHANGED <<keyBits, txState, clientSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, ackedState, rxSeen, outage, outagePkts, outageCount, roamCount, dropCount,
                   forgeCount, replayCount, pendingC2S, nonceReused, unauthRoam, replayAccepted,
                   unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

DeliverS2C ==
    /\ ~outage
    /\ \E p \in pendingS2C:
        /\ pendingS2C' = pendingS2C \ {p}
        /\ IF p.auth /\ p.ep = clientEp /\ p.ack > ackedState
           THEN ackedState' = p.ack
           ELSE UNCHANGED ackedState
    /\ UNCHANGED <<keyBits, txState, clientSeq, serverSeq, clientEp, serverPeer, serverLastRoam,
                   delivered, rxSeen, serverNeedAck, outage, outagePkts, outageCount, roamCount, dropCount,
                   forgeCount, replayCount, pendingC2S, nonceReused, unauthRoam, replayAccepted,
                   unorderedDeliver, sessionDropped, held, holdCount, staleRoam>>

DoneStutter ==
    /\ ( (delivered = MaxState /\ ackedState = MaxState)
       \/ (Mode = "noroam" /\ serverPeer # "none" /\ clientEp # serverPeer) )
    /\ UNCHANGED vars

Next ==
    \/ ClientWrite \/ ClientRoam \/ EnterOutage \/ LeaveOutage
    \/ SendC2S \/ WitnessReuseNonce \/ DropC2S \/ AttackerForge \/ ReplayAttack \/ AttackerHold \/ AttackerRelease
    \/ DeliverC2S \/ SendS2C \/ DeliverS2C \/ DoneStutter

Spec == Init /\ [][Next]_vars

FairSpec ==
    /\ Spec
    /\ WF_vars(ClientWrite)
    /\ WF_vars(LeaveOutage)
    /\ SF_vars(SendC2S)
    /\ SF_vars(DeliverC2S)
    /\ SF_vars(SendS2C)
    /\ SF_vars(DeliverS2C)

PostQuantumKey == keyBits = 256
MonotonicNonce == ~nonceReused
AuthBeforeRoam == ~unauthRoam
NoStaleRoam == ~staleRoam
NoReplayAccepted == ~replayAccepted
OrderedDelivery == ~unorderedDeliver
SessionPreserved == ~sessionDropped
AckBound == ackedState <= delivered /\ delivered <= txState

ResumesAfterOutageAndRoam == <>(delivered = MaxState /\ ackedState = MaxState)
=============================================================================
