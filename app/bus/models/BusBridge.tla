------------------------------ MODULE BusBridge ------------------------------
(***************************************************************************)
(* The bridge between v2's bus and the outside message bus (app/bus/      *)
(* bridge.h, roadmap row 6.1 t-sp-bridge): while some AIs run in v2 and   *)
(* the rest still in v1, they message each other through the outside bus  *)
(* (nova-bus), in both directions.                                        *)
(*                                                                         *)
(* Out: v2 to the outside, as v1's relay (src/server/bus_relay.h). The   *)
(* outside bus applies EVERY append: nova-bus send has no idempotency key *)
(* and never retries. So a message is appended at most once. A send to an *)
(* outside name is accepted only once it is durable in the bridge's       *)
(* outbox (OutsideBridge::enqueue, through BusEngine::send's relay hook). *)
(* take_due marks it sending in the store before the transport has it    *)
(* (as v1 notes a nonce before its send); finish ends the attempt:        *)
(* Relayed records it relayed, only now; Refused (nova-bus refused it)    *)
(* and NotStarted (the send could not be started) settle it not sent,     *)
(* never retried, its sender told why; Unknown (cut, appended or not)    *)
(* settles it unknown, never sent again, its sender told it may or may    *)
(* not have                                                               *)
(* arrived. An answer whose save fails leaves it sending; a message       *)
(* sending that no attempt runs (after that, or a crash) is unknown too   *)
(* (recover, at start and on every tick).                                  *)
(* An attempt cut, or orphaned by a crash, may still append (a stray).     *)
(*                                                                         *)
(* In: the outside to v2. The outside bus delivers a message on one of   *)
(* v2's inboxes until v2 acknowledges it (nova-bus hook --exec: exit 0    *)
(* is the delivery). v2 applies it and records its dedupe key, inbox and  *)
(* the outside bus's id, in ONE store commit (BusEngine::receive_bridge), *)
(* and acknowledges only after that commit. A message redelivered after a *)
(* crash between the commit and the acknowledgement is a duplicate,       *)
(* dropped. The outside bus's ids are per inbox: two inboxes may hold the *)
(* same id (v1 models/BusDelivery.tla), so the key carries the inbox.     *)
(*                                                                         *)
(* Sprint DEAL claim (OutsideBridge::begin_sprint_claim): claiming a card *)
(* through nova-sprint wake mutates external sprint state before v2 opens *)
(* the AI's brief turn. Before wake runs, v2 writes a durable             *)
(* SprintClaimIntent under (inbox, outside_id). Once wake claims the      *)
(* card, commit_sprint_claim commits the brief turn and dedupe key to     *)
(* v2's bus and clears the intent. If v2 crashes during wake, startup     *)
(* recovery finds every surviving SprintClaimIntent and either commits    *)
(* the recovered brief turn under the same (inbox, outside_id) (so any    *)
(* outside stream replay deduplicates) or releases the card and clears    *)
(* the intent: no taken card is ever left without a turn or a release     *)
(* (NoSilentTakenCard).                                                   *)
(*                                                                         *)
(* v2 may crash between any two steps (its memory goes: attempts it was  *)
(* watching, messages it applied but had not acknowledged, running wake   *)
(* claims); the outside bus may be down for as long as it likes (bounded *)
(* here by MaxOutages outages, each of any length).                       *)
(*                                                                         *)
(* Mode "ok" is the code. The rest are reversed witnesses, each refused: *)
(*   record_before_relay    the relayed key recorded when the attempt    *)
(*                          starts: a refused relay loses the message    *)
(*   resend                 a message cut before its answer (or by a     *)
(*                          crash) is sent again: applied twice          *)
(*   no_dedupe              inbound applied without the dedupe check: a  *)
(*                          redelivery is applied twice                  *)
(*   key_without_inbox      the inbound key is the outside id alone: a   *)
(*                          second inbox's message with the same id is   *)
(*                          taken for a duplicate, acknowledged, lost    *)
(*   recover_in_flight      recover settles a message whose attempt still*)
(*                          runs                                         *)
(*   refused_requeued       a refused message is made pending, sent again*)
(*   no_sprint_claim_intent wake claims a card without first persisting  *)
(*                          SprintClaimIntent: a crash strands the taken *)
(*                          card with neither a turn nor recovery        *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Out,          \* outbound messages (v2 to the outside), by number
          InMsgs,       \* inbound messages (the outside to v2), by number
          Deals,        \* inbound sprint DEAL messages that claim an outside card, by number
          InboxOf,      \* [InMsgs -> inbox name]: the v2 inbox it arrives on
          IdOf,         \* [InMsgs -> Nat]: the outside bus's id for it (per inbox)
          MaxCrashes,
          MaxOutages,
          Mode

Modes == {"ok", "record_before_relay", "resend", "no_dedupe", "key_without_inbox", "recover_in_flight",
          "refused_requeued", "no_sprint_claim_intent"}
ASSUME Mode \in Modes
ASSUME MaxCrashes \in Nat /\ MaxOutages \in Nat
ASSUME \A m1, m2 \in InMsgs : (m1 # m2) => (InboxOf[m1] # InboxOf[m2] \/ IdOf[m1] # IdOf[m2])

\* The main configuration's inbound messages: two inboxes, one id each, the same id on both.
DefaultInboxOf == [m \in InMsgs |-> IF m = 1 THEN "a" ELSE "b"]
DefaultIdOf == [m \in InMsgs |-> 1]

OutboxStates == {"none", "pending", "sending", "relayed", "unknown", "not_sent"}
AttemptStates == {"idle", "started", "appended"}
ClaimIntentStates == {"none", "claiming"}
CardOwnerStates == {"sprint", "taken", "released"}

VARIABLES
    accepted,     \* SUBSET Out: the sender was given a receipt (the outbox commit made)
    refused,      \* SUBSET Out: ghost: messages an attempt of which ended Refused or NotStarted
    outbox,       \* [Out -> OutboxStates]: the bridge's durable record of each key
    attempt,      \* [Out -> AttemptStates]: the attempt v2 is watching (v2 memory: idle when none)
    strays,       \* SUBSET Out: attempts v2 no longer watches that may still append
    outApplied,   \* [Out -> Nat]: times the outside applied the message
    published,    \* SUBSET InMsgs: on the outside bus for v2's inbox
    handling,     \* SUBSET InMsgs: applied or found duplicate, acknowledgement not yet sent (v2 memory)
    acked,        \* SUBSET InMsgs: acknowledged; the outside bus will not deliver it again
    inApplied,    \* [InMsgs -> Nat]: times v2's bus applied the message
    claimIntent,  \* [Deals -> ClaimIntentStates]: durable SprintClaimIntent in the bridge's store
    claimingNow,  \* SUBSET Deals: active nova-sprint wake attempts in this v2 image's memory
    cardOwner,    \* [Deals -> CardOwnerStates]: external sprint card ownership
    dealTurn,     \* [Deals -> Nat]: times v2's bus applied the claimed card's brief turn
    dealAcked,    \* SUBSET Deals: acknowledged on the outside bus stream
    up,           \* BOOLEAN: the outside bus is reachable
    crashes,      \* 0..MaxCrashes
    outages       \* 0..MaxOutages

vars == <<accepted, refused, outbox, attempt, strays, outApplied, published, handling, acked, inApplied,
          claimIntent, claimingNow, cardOwner, dealTurn, dealAcked, up, crashes, outages>>
outVars == <<accepted, refused, outbox, attempt, strays, outApplied>>
inVars == <<published, handling, acked, inApplied>>
dealVars == <<claimIntent, claimingNow, cardOwner, dealTurn, dealAcked>>
envVars == <<up, crashes, outages>>

TypeOK ==
    /\ accepted \subseteq Out
    /\ refused \subseteq Out
    /\ outbox \in [Out -> OutboxStates]
    /\ attempt \in [Out -> AttemptStates]
    /\ strays \subseteq Out
    /\ outApplied \in [Out -> Nat]
    /\ published \subseteq InMsgs
    /\ handling \subseteq published
    /\ acked \subseteq published
    /\ inApplied \in [InMsgs -> Nat]
    /\ claimIntent \in [Deals -> ClaimIntentStates]
    /\ claimingNow \subseteq Deals
    /\ cardOwner \in [Deals -> CardOwnerStates]
    /\ dealTurn \in [Deals -> Nat]
    /\ dealAcked \subseteq Deals
    /\ up \in BOOLEAN
    /\ crashes \in 0..MaxCrashes
    /\ outages \in 0..MaxOutages

Init ==
    /\ accepted = {}
    /\ refused = {}
    /\ outbox = [o \in Out |-> "none"]
    /\ attempt = [o \in Out |-> "idle"]
    /\ strays = {}
    /\ outApplied = [o \in Out |-> 0]
    /\ published = {}
    /\ handling = {}
    /\ acked = {}
    /\ inApplied = [m \in InMsgs |-> 0]
    /\ claimIntent = [d \in Deals |-> "none"]
    /\ claimingNow = {}
    /\ cardOwner = [d \in Deals |-> "sprint"]
    /\ dealTurn = [d \in Deals |-> 0]
    /\ dealAcked = {}
    /\ up = TRUE
    /\ crashes = 0
    /\ outages = 0

----------------------------------------------------------------------------
\* Out: v2 to the outside.

\* The outside bus applies every append.
Applied(o) == outApplied[o] + 1

\* What an attempt that ended without an answer leaves: unknown, never sent again (resend: pending, sent again).
Unclear == IF Mode = "resend" THEN "pending" ELSE "unknown"

\* A send to an outside name: durable in the outbox, then the receipt.
Accept(o) ==
    /\ outbox[o] = "none"
    /\ outbox' = [outbox EXCEPT ![o] = "pending"]
    /\ accepted' = accepted \cup {o}
    /\ UNCHANGED <<attempt, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars
    /\ UNCHANGED refused

\* The same key sent again (a retry of a send whose receipt was lost): collapsed onto the first, nothing changes.
AcceptAgain(o) ==
    /\ o \in accepted
    /\ UNCHANGED vars

\* take_due: the due pending messages (any non-empty set of them: which are due is the backoff's choice) are marked
\* sending in the store and each starts an attempt.
CanStart(o) == outbox[o] = "pending" /\ attempt[o] = "idle"
StartSet(S) ==
    /\ S # {}
    /\ \A o \in S : CanStart(o)
    /\ attempt' = [o \in Out |-> IF o \in S THEN "started" ELSE attempt[o]]
    /\ outbox' = [o \in Out |-> IF o \in S THEN (IF Mode = "record_before_relay" THEN "relayed" ELSE "sending")
                                           ELSE outbox[o]]
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars
    /\ UNCHANGED refused
Start(o) == StartSet({o})

\* The transport appends the message to the outside bus, which applies it.
Wire(o) ==
    /\ up
    /\ attempt[o] = "started"
    /\ attempt' = [attempt EXCEPT ![o] = "appended"]
    /\ outApplied' = [outApplied EXCEPT ![o] = Applied(o)]
    /\ UNCHANGED <<accepted, outbox, strays>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars
    /\ UNCHANGED refused

\* finish moves only a message the store says is sending (with record_before_relay it already says relayed).
Ended(o, to) == [outbox EXCEPT ![o] = IF outbox[o] = "sending" THEN to ELSE outbox[o]]

\* finish(Relayed): the transport said it took the message. Only now is the key recorded as relayed.
Ack(o) ==
    /\ attempt[o] = "appended"
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ outbox' = Ended(o, "relayed")
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars
    /\ UNCHANGED refused

\* finish(Unknown): cut before its answer, appended or not: unknown, never sent again. An attempt cut before it
\* appended may still append (a stray).
Cut(o) ==
    /\ attempt[o] \in {"started", "appended"}
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ outbox' = Ended(o, Unclear)
    /\ strays' = IF attempt[o] = "started" THEN strays \cup {o} ELSE strays
    /\ UNCHANGED <<accepted, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars
    /\ UNCHANGED refused

\* finish(Refused) and finish(NotStarted): nothing was appended (nova-bus refused it, the outside bus was down, or the
\* send could not be started): not sent, never retried, its sender told.
Refuse(o) ==
    /\ attempt[o] = "started"
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ outbox' = Ended(o, IF Mode = "refused_requeued" THEN "pending" ELSE "not_sent")
    /\ refused' = refused \cup {o}
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars

\* The attempt ended but finish could not save its answer: the store still says sending, and no attempt runs. An
\* attempt that had not appended may still append (its answer may have been a cut).
LoseAnswer(o) ==
    /\ attempt[o] \in {"started", "appended"}
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ strays' = IF attempt[o] = "started" THEN strays \cup {o} ELSE strays
    /\ UNCHANGED <<accepted, outbox, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars
    /\ UNCHANGED refused

\* recover on the tick: every message the store says is sending that no attempt runs is unknown, never resent.
\* (recover_in_flight: also one an attempt of this image still runs.)
Orphans == {o \in Out : outbox[o] = "sending" /\ (Mode = "recover_in_flight" \/ attempt[o] = "idle")}
Recover ==
    /\ Orphans # {}
    /\ outbox' = [o \in Out |-> IF o \in Orphans THEN Unclear ELSE outbox[o]]
    /\ UNCHANGED <<accepted, attempt, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars
    /\ UNCHANGED envVars /\ UNCHANGED refused

StrayWire(o) ==
    /\ up
    /\ o \in strays
    /\ strays' = strays \ {o}
    /\ outApplied' = [outApplied EXCEPT ![o] = Applied(o)]
    /\ UNCHANGED <<accepted, outbox, attempt>> /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED envVars
    /\ UNCHANGED refused

StrayEnd(o) ==
    /\ o \in strays
    /\ strays' = strays \ {o}
    /\ UNCHANGED <<accepted, outbox, attempt, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED dealVars
    /\ UNCHANGED envVars /\ UNCHANGED refused

----------------------------------------------------------------------------
\* In: the outside to v2.

\* The key v2 dedupes an inbound message by: its inbox and the outside bus's id (key_without_inbox: the id alone).
SameKey(m1, m2) == IF Mode = "key_without_inbox" THEN IdOf[m1] = IdOf[m2]
                   ELSE InboxOf[m1] = InboxOf[m2] /\ IdOf[m1] = IdOf[m2]
Seen(m) == \E m2 \in InMsgs : SameKey(m, m2) /\ inApplied[m2] > 0

\* An AI outside v2 sends to a v2 inbox.
Publish(m) ==
    /\ up
    /\ m \notin published
    /\ published' = published \cup {m}
    /\ UNCHANGED outVars /\ UNCHANGED <<handling, acked, inApplied>> /\ UNCHANGED dealVars /\ UNCHANGED envVars

\* The outside bus delivers a message v2 has not acknowledged (again, after a crash). v2 applies it and records its
\* key in one commit, unless the key is already recorded (a duplicate, dropped).
Deliver(m) ==
    /\ up
    /\ m \in published \ acked
    /\ m \notin handling
    /\ handling' = handling \cup {m}
    /\ inApplied' = IF Mode = "no_dedupe" \/ ~Seen(m)
                    THEN [inApplied EXCEPT ![m] = @ + 1]
                    ELSE inApplied
    /\ UNCHANGED outVars /\ UNCHANGED <<published, acked>> /\ UNCHANGED dealVars /\ UNCHANGED envVars

\* The acknowledgement, sent only after the commit: the outside bus will not deliver it again.
AckIn(m) ==
    /\ up
    /\ m \in handling
    /\ handling' = handling \ {m}
    /\ acked' = acked \cup {m}
    /\ UNCHANGED outVars /\ UNCHANGED <<published, inApplied>> /\ UNCHANGED dealVars /\ UNCHANGED envVars

----------------------------------------------------------------------------
\* Sprint DEAL claim: durable intent before external nova-sprint wake, turn commit or release on recovery.

\* Before nova-sprint wake runs, OutsideBridge::begin_sprint_claim records a durable SprintClaimIntent.
\* Under Mode = "no_sprint_claim_intent", wake runs without persisting the durable intent.
BeginSprintClaim(d) ==
    /\ up
    /\ cardOwner[d] = "sprint"
    /\ d \notin claimingNow
    /\ claimIntent[d] = "none"
    /\ dealTurn[d] = 0
    /\ d \notin dealAcked
    /\ claimingNow' = claimingNow \cup {d}
    /\ claimIntent' = [claimIntent EXCEPT ![d] = IF Mode = "no_sprint_claim_intent" THEN "none" ELSE "claiming"]
    /\ UNCHANGED <<cardOwner, dealTurn, dealAcked>> /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED envVars

\* External nova-sprint wake claims the card in the sprint store before v2 opens the brief turn.
ClaimCardOutside(d) ==
    /\ up
    /\ d \in claimingNow
    /\ cardOwner[d] = "sprint"
    /\ cardOwner' = [cardOwner EXCEPT ![d] = "taken"]
    /\ UNCHANGED <<claimIntent, claimingNow, dealTurn, dealAcked>> /\ UNCHANGED outVars /\ UNCHANGED inVars
    /\ UNCHANGED envVars

\* nova-sprint wake found no card to take: clear the durable intent and acknowledge the DEAL message.
FinishUnclaimedDeal(d) ==
    /\ d \in claimingNow
    /\ cardOwner[d] = "sprint"
    /\ claimingNow' = claimingNow \ {d}
    /\ claimIntent' = [claimIntent EXCEPT ![d] = "none"]
    /\ cardOwner' = [cardOwner EXCEPT ![d] = "released"]
    /\ dealAcked' = dealAcked \cup {d}
    /\ UNCHANGED dealTurn /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED envVars

\* nova-sprint wake succeeded: OutsideBridge::commit_sprint_claim commits the brief turn + (inbox, outside_id) dedupe
\* key in BusEngine and clears the durable SprintClaimIntent.
CommitClaimedDeal(d) ==
    /\ d \in claimingNow
    /\ cardOwner[d] = "taken"
    /\ claimingNow' = claimingNow \ {d}
    /\ claimIntent' = [claimIntent EXCEPT ![d] = "none"]
    /\ dealTurn' = [dealTurn EXCEPT ![d] = IF Mode = "no_dedupe" \/ @ = 0 THEN @ + 1 ELSE @]
    /\ UNCHANGED <<cardOwner, dealAcked>> /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED envVars

\* The DEAL stream entry is acknowledged after commit (or replayed after crash recovery and deduplicated by key).
AckDeal(d) ==
    /\ up
    /\ d \notin dealAcked
    /\ d \notin claimingNow
    /\ claimIntent[d] = "none"
    /\ cardOwner[d] = "taken"
    /\ dealTurn[d] >= 1
    /\ dealAcked' = dealAcked \cup {d}
    /\ dealTurn' = [dealTurn EXCEPT ![d] = IF Mode = "no_dedupe" THEN @ + 1 ELSE @]
    /\ UNCHANGED <<claimIntent, claimingNow, cardOwner>> /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED envVars

\* Startup recovery finds a surviving SprintClaimIntent whose card was taken outside: delivers the recovered brief turn
\* under the same (inbox, outside_id) dedupe key and clears the intent.
RecoverClaimedDeal(d) ==
    /\ up
    /\ d \notin claimingNow
    /\ claimIntent[d] = "claiming"
    /\ cardOwner[d] = "taken"
    /\ claimIntent' = [claimIntent EXCEPT ![d] = "none"]
    /\ dealTurn' = [dealTurn EXCEPT ![d] = IF Mode = "no_dedupe" \/ @ = 0 THEN @ + 1 ELSE @]
    /\ UNCHANGED <<claimingNow, cardOwner, dealAcked>> /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED envVars

\* Startup recovery finds a surviving SprintClaimIntent whose card was not taken (or releases it back to sprint) and
\* clears the intent.
RecoverReleaseDeal(d) ==
    /\ up
    /\ d \notin claimingNow
    /\ claimIntent[d] = "claiming"
    /\ claimIntent' = [claimIntent EXCEPT ![d] = "none"]
    /\ cardOwner' = [cardOwner EXCEPT ![d] = "released"]
    /\ dealAcked' = dealAcked \cup {d}
    /\ UNCHANGED <<claimingNow, dealTurn>> /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED envVars

----------------------------------------------------------------------------
\* v2 crashes and starts again: its memory goes, its store stays. An attempt it was watching that had not appended
\* may still append. Any surviving SprintClaimIntent stays on disk for startup recovery.
Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ attempt' = [o \in Out |-> "idle"]
    /\ strays' = strays \cup {o \in Out : attempt[o] = "started"}
    /\ handling' = {}
    /\ claimingNow' = {}
    \* recover: a message the store says is sending had its answer lost with the image that sent it.
    /\ outbox' = [o \in Out |-> IF outbox[o] = "sending" THEN Unclear ELSE outbox[o]]
    /\ UNCHANGED <<accepted, refused, outApplied>> /\ UNCHANGED <<published, acked, inApplied>>
    /\ UNCHANGED <<claimIntent, cardOwner, dealTurn, dealAcked>>
    /\ UNCHANGED <<up, outages>>

\* The outside bus goes down (for as long as it likes) and comes back.
Down ==
    /\ up
    /\ outages < MaxOutages
    /\ up' = FALSE
    /\ outages' = outages + 1
    /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED crashes

Up ==
    /\ ~up
    /\ up' = TRUE
    /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED dealVars /\ UNCHANGED <<crashes, outages>>

Next ==
    \/ \E o \in Out : Accept(o) \/ AcceptAgain(o) \/ Wire(o) \/ Ack(o) \/ Cut(o) \/ Refuse(o)
                      \/ LoseAnswer(o) \/ StrayWire(o) \/ StrayEnd(o)
    \/ Recover
    \/ \E S \in SUBSET Out : StartSet(S)
    \/ \E m \in InMsgs : Publish(m) \/ Deliver(m) \/ AckIn(m)
    \/ \E d \in Deals : BeginSprintClaim(d) \/ ClaimCardOutside(d) \/ FinishUnclaimedDeal(d)
                        \/ CommitClaimedDeal(d) \/ AckDeal(d) \/ RecoverClaimedDeal(d) \/ RecoverReleaseDeal(d)
    \/ Crash \/ Down \/ Up

Spec == Init /\ [][Next]_vars

\* Liveness: the bridge keeps going (Start, Ack, Deliver, AckIn, sprint claim completion/recovery, the bus coming back).
Fairness ==
    /\ \A o \in Out : WF_vars(Start(o)) /\ SF_vars(Wire(o)) /\ WF_vars(Ack(o)) /\ WF_vars(StrayEnd(o))
    /\ \A m \in InMsgs : SF_vars(Deliver(m)) /\ SF_vars(AckIn(m))
    /\ \A d \in Deals : SF_vars(ClaimCardOutside(d)) /\ WF_vars(CommitClaimedDeal(d))
                        /\ SF_vars(RecoverClaimedDeal(d)) /\ SF_vars(RecoverReleaseDeal(d)) /\ SF_vars(AckDeal(d))
    /\ WF_vars(Up) /\ WF_vars(Recover)
LiveSpec == Spec /\ Fairness

----------------------------------------------------------------------------
\* Nothing lost silently: an accepted outbound message is in the outbox until it settles, relayed (and so applied
\* outside), unknown (its sender told it may or may not have arrived) or not sent (its sender told why); an
\* acknowledged inbound message was applied; an acknowledged taken DEAL delivered its brief turn.
OutNothingLost == \A o \in accepted : outbox[o] # "none" /\ (outbox[o] = "relayed" => outApplied[o] >= 1)
InNothingLost == \A m \in acked : inApplied[m] >= 1
DealNothingLost == \A d \in dealAcked : (cardOwner[d] = "taken" => dealTurn[d] >= 1)
NothingLost == OutNothingLost /\ InNothingLost /\ DealNothingLost

\* No taken sprint card is ever stranded silently when wake is not running: either its brief turn was already
\* committed in BusEngine, or a durable SprintClaimIntent exists on disk to recover or release it.
NoSilentTakenCard ==
    \A d \in Deals :
        (cardOwner[d] = "taken" /\ d \notin claimingNow) =>
            (dealTurn[d] >= 1 \/ claimIntent[d] = "claiming")

\* Nothing applied twice: out, appended at most once (the outside bus applies every append); in and deal turns, once.
OutAppliedOnce == \A o \in Out : outApplied[o] <= 1
InAppliedOnce == \A m \in InMsgs : inApplied[m] <= 1
DealAppliedOnce == \A d \in Deals : dealTurn[d] <= 1
AppliedOnce == OutAppliedOnce /\ InAppliedOnce /\ DealAppliedOnce

\* The relayed key is recorded only after the relay succeeded.
RecordedAfterRelay == \A o \in Out : outbox[o] = "relayed" => outApplied[o] >= 1

\* An attempt v2 watches has its message marked sending: nothing settles a message under a running attempt.
WatchedIsSending == \A o \in Out : attempt[o] # "idle" => outbox[o] = "sending"

\* A refused message stays not sent: it is never retried.
RefusedStaysNotSent == \A o \in refused : outbox[o] = "not_sent"

\* Only an accepted message is ever relayed or applied outside.
OnlyAccepted == \A o \in Out : (outbox[o] # "none" \/ outApplied[o] > 0) => o \in accepted

\* Every accepted message settles (relayed, unknown or not sent); every published one is applied by v2 and
\* acknowledged; every started sprint claim settles either taken-with-turn or released.
OutSettles == \A o \in Out : (o \in accepted) ~> (outbox[o] \in {"relayed", "unknown", "not_sent"})
InArrives == \A m \in InMsgs : (m \in published) ~> (m \in acked /\ inApplied[m] = 1)
DealSettles ==
    \A d \in Deals :
        (claimIntent[d] = "claiming" \/ d \in claimingNow \/ cardOwner[d] = "taken") ~>
            (claimIntent[d] = "none" /\ d \notin claimingNow /\
             ((cardOwner[d] = "taken" /\ dealTurn[d] = 1 /\ d \in dealAcked) \/
              (cardOwner[d] = "released" /\ dealTurn[d] = 0)))
=============================================================================
