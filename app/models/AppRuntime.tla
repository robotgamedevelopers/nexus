----------------------------- MODULE AppRuntime -----------------------------
(***************************************************************************)
(* nexus application, layer A1 (docs/design/nexus-2-layers.md, §A1):       *)
(* formal state machine for AppModule manifest/rollback checks, AppHost    *)
(* handover + lent-process adoption before Ready, queued channel drain     *)
(* before handover emission, injected-clock heartbeat liveness deadlines,  *)
(* and the structural rescue-chord guard.                                  *)
(*                                                                         *)
(* Mode "runtime" is the code. The 5 reversed witnesses (witnesses/):      *)
(*   "earlyready"    permits Ready before required handover/lent adoption  *)
(*   "badmanifest"   accepts incompatible core version or non-rollbackable *)
(*   "dropdrain"     emits swap Handover with unflushed queued channels    *)
(*   "missedbeat"    stays ready past heartbeat liveness deadline          *)
(*   "rescueaccept"  delivers RescueChord input instead of refusing        *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS CoreMajor, CoreMinor, MaxPending, MaxClock, BeatTimeout, RequireHandover, ExpectedHeld, Mode

ASSUME Mode \in {"runtime", "earlyready", "badmanifest", "dropdrain", "missedbeat", "rescueaccept"}

VARIABLES
    phase,               \* "awaiting_hello", "adopting", "ready", "draining", "handed_over", "refused", "closed"
    requireHandover,     \* BOOLEAN: current host requires initial handover before ready
    expectedHeld,        \* Nat: number of lent handles required before ready
    beatTimeout,         \* Nat: 0 disables deadline check
    manifestOk,          \* BOOLEAN: active manifest matches CoreMajor/minMinor/rollback rules
    handoverAdopted,     \* BOOLEAN: swap handover state has been adopted
    heldAdopted,         \* Nat: count of lent held processes adopted
    pendingOutbound,     \* Nat: count of queued outbound channel frames not yet flushed
    nowMs,               \* Nat: current monotonic clock ms
    lastBeatSentMs,      \* Nat: last outbound beat ms
    lastPeerBeatMs,      \* Nat: last peer beat ms
    earlyReadyEmitted,   \* sticky latch
    badManifestAccepted, \* sticky latch
    unflushedOnHandover, \* sticky latch
    deadlineBreached,    \* sticky latch
    rescueDelivered      \* sticky latch

vars == <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
          handoverAdopted, heldAdopted, pendingOutbound,
          nowMs, lastBeatSentMs, lastPeerBeatMs,
          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
          deadlineBreached, rescueDelivered>>

Phases == {"awaiting_hello", "adopting", "ready", "draining", "handed_over", "refused", "closed"}

Init ==
    /\ phase = "awaiting_hello"
    /\ requireHandover = RequireHandover
    /\ expectedHeld = ExpectedHeld
    /\ beatTimeout = BeatTimeout
    /\ manifestOk = FALSE
    /\ handoverAdopted = FALSE
    /\ heldAdopted = 0
    /\ pendingOutbound = 0
    /\ nowMs = 0
    /\ lastBeatSentMs = 0
    /\ lastPeerBeatMs = 0
    /\ earlyReadyEmitted = FALSE
    /\ badManifestAccepted = FALSE
    /\ unflushedOnHandover = FALSE
    /\ deadlineBreached = FALSE
    /\ rescueDelivered = FALSE

DeadlineExceededAt(t) ==
    /\ phase \in {"ready", "draining"}
    /\ beatTimeout > 0
    /\ ( (t > lastBeatSentMs /\ (t - lastBeatSentMs > beatTimeout))
         \/ (t > lastPeerBeatMs /\ (t - lastPeerBeatMs > beatTimeout)) )

ReadyAllowed ==
    /\ (~requireHandover \/ handoverAdopted)
    /\ (heldAdopted >= expectedHeld)

\* Manifest compatibility & Hello handshake.
DoHandshake(majOk, minOk, rollbackOk, t) ==
    /\ phase = "awaiting_hello"
    /\ t >= nowMs /\ t <= MaxClock
    /\ IF majOk /\ minOk /\ rollbackOk THEN
          /\ phase' = "adopting"
          /\ manifestOk' = TRUE
          /\ nowMs' = t
          /\ lastBeatSentMs' = t
          /\ lastPeerBeatMs' = t
          /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>
       ELSE IF Mode = "badmanifest" THEN
          /\ phase' = "adopting"
          /\ manifestOk' = FALSE
          /\ badManifestAccepted' = TRUE
          /\ nowMs' = t
          /\ lastBeatSentMs' = t
          /\ lastPeerBeatMs' = t
          /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       earlyReadyEmitted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>
       ELSE
          /\ phase' = "refused"
          /\ manifestOk' = FALSE
          /\ nowMs' = t
          /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       lastBeatSentMs, lastPeerBeatMs,
                       earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>

AdoptHandover ==
    /\ phase \in {"adopting", "ready", "draining"}
    /\ ~handoverAdopted
    /\ handoverAdopted' = TRUE
    /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                 heldAdopted, pendingOutbound, nowMs, lastBeatSentMs, lastPeerBeatMs,
                 earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                 deadlineBreached, rescueDelivered>>

AdoptLent ==
    /\ phase \in {"adopting", "ready", "draining"}
    /\ heldAdopted < expectedHeld + 1
    /\ heldAdopted' = heldAdopted + 1
    /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                 handoverAdopted, pendingOutbound, nowMs, lastBeatSentMs, lastPeerBeatMs,
                 earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                 deadlineBreached, rescueDelivered>>

MarkReady(t) ==
    /\ phase = "adopting"
    /\ t >= nowMs /\ t <= MaxClock
    /\ IF ReadyAllowed THEN
          /\ phase' = "ready"
          /\ nowMs' = t
          /\ lastBeatSentMs' = t
          /\ lastPeerBeatMs' = t
          /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>
       ELSE IF Mode = "earlyready" THEN
          /\ phase' = "ready"
          /\ earlyReadyEmitted' = TRUE
          /\ nowMs' = t
          /\ lastBeatSentMs' = t
          /\ lastPeerBeatMs' = t
          /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>
       ELSE
          /\ nowMs' = t
          /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       lastBeatSentMs, lastPeerBeatMs,
                       earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>

QueueChannel ==
    /\ phase = "ready"
    /\ pendingOutbound < MaxPending
    /\ pendingOutbound' = pendingOutbound + 1
    /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                 handoverAdopted, heldAdopted, nowMs, lastBeatSentMs, lastPeerBeatMs,
                 earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                 deadlineBreached, rescueDelivered>>

FlushOne ==
    /\ phase \in {"ready", "draining"}
    /\ pendingOutbound > 0
    /\ pendingOutbound' = pendingOutbound - 1
    /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                 handoverAdopted, heldAdopted, nowMs, lastBeatSentMs, lastPeerBeatMs,
                 earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                 deadlineBreached, rescueDelivered>>

BeginDrain ==
    /\ phase = "ready"
    /\ phase' = "draining"
    /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                 handoverAdopted, heldAdopted, pendingOutbound,
                 nowMs, lastBeatSentMs, lastPeerBeatMs,
                 earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                 deadlineBreached, rescueDelivered>>

EmitHandover ==
    /\ phase = "draining"
    /\ IF pendingOutbound = 0 THEN
          /\ phase' = "handed_over"
          /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       nowMs, lastBeatSentMs, lastPeerBeatMs,
                       earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>
       ELSE IF Mode = "dropdrain" THEN
          /\ phase' = "handed_over"
          /\ unflushedOnHandover' = TRUE
          /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       nowMs, lastBeatSentMs, lastPeerBeatMs,
                       earlyReadyEmitted, badManifestAccepted,
                       deadlineBreached, rescueDelivered>>
       ELSE
          UNCHANGED vars

AdvanceClock(t) ==
    /\ t >= nowMs /\ t <= MaxClock
    /\ nowMs' = t
    /\ IF DeadlineExceededAt(t) THEN
          IF Mode = "missedbeat" THEN
             /\ deadlineBreached' = TRUE
             /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound,
                          lastBeatSentMs, lastPeerBeatMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          rescueDelivered>>
          ELSE
             /\ phase' = "refused"
             /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound,
                          lastBeatSentMs, lastPeerBeatMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          deadlineBreached, rescueDelivered>>
       ELSE
          UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                       handoverAdopted, heldAdopted, pendingOutbound,
                       lastBeatSentMs, lastPeerBeatMs,
                       earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>

SendHeartbeat(t) ==
    /\ phase \in {"ready", "draining"}
    /\ t >= nowMs /\ t <= MaxClock
    /\ nowMs' = t
    /\ IF beatTimeout > 0 /\ t > lastBeatSentMs /\ (t - lastBeatSentMs > beatTimeout) THEN
          IF Mode = "missedbeat" THEN
             /\ lastBeatSentMs' = t
             /\ deadlineBreached' = TRUE
             /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound, lastPeerBeatMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          rescueDelivered>>
          ELSE
             /\ phase' = "refused"
             /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound,
                          lastBeatSentMs, lastPeerBeatMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          deadlineBreached, rescueDelivered>>
       ELSE
          /\ lastBeatSentMs' = t
          /\ IF beatTimeout > 0 /\ t > lastPeerBeatMs /\ (t - lastPeerBeatMs > beatTimeout) THEN
                IF Mode = "missedbeat" THEN
                   /\ deadlineBreached' = TRUE
                   /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                                handoverAdopted, heldAdopted, pendingOutbound, lastPeerBeatMs,
                                earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                                rescueDelivered>>
                ELSE
                   /\ phase' = "refused"
                   /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                                handoverAdopted, heldAdopted, pendingOutbound, lastPeerBeatMs,
                                earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                                deadlineBreached, rescueDelivered>>
             ELSE
                UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                             handoverAdopted, heldAdopted, pendingOutbound, lastPeerBeatMs,
                             earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                             deadlineBreached, rescueDelivered>>

RecvHeartbeat(t) ==
    /\ phase \in {"ready", "draining"}
    /\ t >= nowMs /\ t <= MaxClock
    /\ nowMs' = t
    /\ IF DeadlineExceededAt(t) THEN
          IF Mode = "missedbeat" THEN
             /\ lastPeerBeatMs' = t
             /\ deadlineBreached' = TRUE
             /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound, lastBeatSentMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          rescueDelivered>>
          ELSE
             /\ phase' = "refused"
             /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound,
                          lastBeatSentMs, lastPeerBeatMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          deadlineBreached, rescueDelivered>>
       ELSE
          /\ lastPeerBeatMs' = t
          /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                       handoverAdopted, heldAdopted, pendingOutbound, lastBeatSentMs,
                       earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                       deadlineBreached, rescueDelivered>>

RecvInput(isRescue) ==
    /\ phase \in {"ready", "draining"}
    /\ IF isRescue THEN
          IF Mode = "rescueaccept" THEN
             /\ rescueDelivered' = TRUE
             /\ UNCHANGED <<phase, requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound,
                          nowMs, lastBeatSentMs, lastPeerBeatMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          deadlineBreached>>
          ELSE
             /\ phase' = "refused"
             /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                          handoverAdopted, heldAdopted, pendingOutbound,
                          nowMs, lastBeatSentMs, lastPeerBeatMs,
                          earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                          deadlineBreached, rescueDelivered>>
       ELSE
          UNCHANGED vars

CloseHost ==
    /\ phase \notin {"closed"}
    /\ phase' = "closed"
    /\ UNCHANGED <<requireHandover, expectedHeld, beatTimeout, manifestOk,
                 handoverAdopted, heldAdopted, pendingOutbound,
                 nowMs, lastBeatSentMs, lastPeerBeatMs,
                 earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                 deadlineBreached, rescueDelivered>>

ResetHost(reqHo, expHeld, bt) ==
    /\ phase' = "awaiting_hello"
    /\ requireHandover' = reqHo
    /\ expectedHeld' = expHeld
    /\ beatTimeout' = bt
    /\ manifestOk' = FALSE
    /\ handoverAdopted' = FALSE
    /\ heldAdopted' = 0
    /\ pendingOutbound' = 0
    /\ nowMs' = 0
    /\ lastBeatSentMs' = 0
    /\ lastPeerBeatMs' = 0
    /\ UNCHANGED <<earlyReadyEmitted, badManifestAccepted, unflushedOnHandover,
                 deadlineBreached, rescueDelivered>>

Next ==
    \/ \E maj, min, rb \in BOOLEAN : DoHandshake(maj, min, rb, nowMs)
    \/ AdoptHandover
    \/ AdoptLent
    \/ MarkReady(nowMs)
    \/ QueueChannel
    \/ FlushOne
    \/ BeginDrain
    \/ EmitHandover
    \/ \E dt \in {1, BeatTimeout + 1} :
         AdvanceClock(IF nowMs + dt <= MaxClock THEN nowMs + dt ELSE MaxClock)
    \/ SendHeartbeat(nowMs)
    \/ RecvHeartbeat(nowMs)
    \/ \E res \in BOOLEAN : RecvInput(res)
    \/ CloseHost
    \/ ResetHost(RequireHandover, ExpectedHeld, BeatTimeout)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in Phases
    /\ requireHandover \in BOOLEAN
    /\ expectedHeld \in Nat
    /\ beatTimeout \in Nat
    /\ manifestOk \in BOOLEAN
    /\ handoverAdopted \in BOOLEAN
    /\ heldAdopted \in Nat
    /\ pendingOutbound \in 0..MaxPending
    /\ nowMs \in 0..MaxClock
    /\ lastBeatSentMs \in 0..MaxClock
    /\ lastPeerBeatMs \in 0..MaxClock

NoEarlyReady ==
    /\ ~earlyReadyEmitted
    /\ (phase \in {"ready", "draining", "handed_over"} => ReadyAllowed)

ManifestCompat ==
    /\ ~badManifestAccepted
    /\ (phase \notin {"awaiting_hello", "refused", "closed"} => manifestOk)

DrainBeforeHandover ==
    /\ ~unflushedOnHandover
    /\ (phase = "handed_over" => pendingOutbound = 0)

LivenessDeadlineEnforced ==
    /\ ~deadlineBreached
    /\ ((phase \in {"ready", "draining"} /\ beatTimeout > 0) =>
         /\ (nowMs <= lastBeatSentMs \/ (nowMs - lastBeatSentMs <= beatTimeout))
         /\ (nowMs <= lastPeerBeatMs \/ (nowMs - lastPeerBeatMs <= beatTimeout)))

RescueChordStripped == ~rescueDelivered
=============================================================================
