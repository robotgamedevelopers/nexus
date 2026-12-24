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
(* v2 may crash between any two steps (its memory goes: attempts it was  *)
(* watching, messages it applied but had not acknowledged); the outside  *)
(* bus may be down for as long as it likes (bounded here by MaxOutages   *)
(* outages, each of any length).                                          *)
(*                                                                         *)
(* Mode "ok" is the code. The rest are reversed witnesses, each refused: *)
(*   record_before_relay  the relayed key recorded when the attempt      *)
(*                        starts: a refused relay loses the message      *)
(*   resend               a message cut before its answer (or by a crash) *)
(*                        is sent again: the outside applies it twice    *)
(*   no_dedupe            inbound applied without the dedupe check: a    *)
(*                        redelivery is applied twice                    *)
(*   key_without_inbox    the inbound key is the outside id alone: a     *)
(*                        second inbox's message with the same id is     *)
(*                        taken for a duplicate, acknowledged, and lost   *)
(*   recover_in_flight    recover settles a message whose attempt still  *)
(*                        runs                                           *)
(*   refused_requeued     a refused message is made pending, sent again  *)
(*   all_at_once          every pending message of an AI is started at   *)
(*                        once, not one after another                     *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Out,          \* outbound messages (v2 to the outside), by number
          InMsgs,       \* inbound messages (the outside to v2), by number
          InboxOf,      \* [InMsgs -> inbox name]: the v2 inbox it arrives on
          IdOf,         \* [InMsgs -> Nat]: the outside bus's id for it (per inbox)
          MaxCrashes,
          MaxOutages,
          Mode

Modes == {"ok", "record_before_relay", "resend", "no_dedupe", "key_without_inbox", "recover_in_flight",
          "refused_requeued", "all_at_once"}
ASSUME Mode \in Modes
ASSUME MaxCrashes \in Nat /\ MaxOutages \in Nat
ASSUME \A m1, m2 \in InMsgs : (m1 # m2) => (InboxOf[m1] # InboxOf[m2] \/ IdOf[m1] # IdOf[m2])

\* The main configuration's inbound messages: two inboxes, one id each, the same id on both.
DefaultInboxOf == [m \in InMsgs |-> IF m = 1 THEN "a" ELSE "b"]
DefaultIdOf == [m \in InMsgs |-> 1]

OutboxStates == {"none", "pending", "sending", "relayed", "unknown", "not_sent"}
AttemptStates == {"idle", "started", "appended"}

VARIABLES
    accepted,    \* SUBSET Out: the sender was given a receipt (the outbox commit made)
    refused,     \* SUBSET Out: ghost: messages an attempt of which ended Refused or NotStarted
    outbox,      \* [Out -> OutboxStates]: the bridge's durable record of each key
    attempt,     \* [Out -> AttemptStates]: the attempt v2 is watching (v2 memory: idle when none)
    strays,      \* SUBSET Out: attempts v2 no longer watches that may still append
    outApplied,  \* [Out -> Nat]: times the outside applied the message
    published,   \* SUBSET InMsgs: on the outside bus for v2's inbox
    handling,    \* SUBSET InMsgs: applied or found duplicate, acknowledgement not yet sent (v2 memory)
    acked,       \* SUBSET InMsgs: acknowledged; the outside bus will not deliver it again
    inApplied,   \* [InMsgs -> Nat]: times v2's bus applied the message
    up,          \* BOOLEAN: the outside bus is reachable
    crashes,     \* 0..MaxCrashes
    outages      \* 0..MaxOutages

vars == <<accepted, refused, outbox, attempt, strays, outApplied, published, handling, acked, inApplied, up, crashes,
          outages>>
outVars == <<accepted, refused, outbox, attempt, strays, outApplied>>
inVars == <<published, handling, acked, inApplied>>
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
    /\ UNCHANGED <<attempt, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

\* The same key sent again (a retry of a send whose receipt was lost): collapsed onto the first, nothing changes.
AcceptAgain(o) ==
    /\ o \in accepted
    /\ UNCHANGED vars

\* Who sends a message: every third is another AI's.
Sender(o) == IF o % 3 = 0 THEN "b" ELSE "a"

\* take_due: of each AI with no attempt running one pending message (any non-empty set of such: which is its oldest, and
\* due, is the outbox's order) is marked sending in the store and starts an attempt.
CanStart(o) ==
    /\ outbox[o] = "pending" /\ attempt[o] = "idle"
    /\ Mode = "all_at_once" \/ \A p \in Out : Sender(p) = Sender(o) => attempt[p] = "idle"
StartSet(S) ==
    /\ S # {}
    /\ \A o \in S : CanStart(o)
    /\ Mode = "all_at_once" \/ \A o, p \in S : Sender(o) = Sender(p) => o = p
    /\ attempt' = [o \in Out |-> IF o \in S THEN "started" ELSE attempt[o]]
    /\ outbox' = [o \in Out |-> IF o \in S THEN (IF Mode = "record_before_relay" THEN "relayed" ELSE "sending")
                                           ELSE outbox[o]]
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused
Start(o) == StartSet({o})

\* The transport appends the message to the outside bus, which applies it.
Wire(o) ==
    /\ up
    /\ attempt[o] = "started"
    /\ attempt' = [attempt EXCEPT ![o] = "appended"]
    /\ outApplied' = [outApplied EXCEPT ![o] = Applied(o)]
    /\ UNCHANGED <<accepted, outbox, strays>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

\* finish moves only a message the store says is sending (with record_before_relay it already says relayed).
Ended(o, to) == [outbox EXCEPT ![o] = IF outbox[o] = "sending" THEN to ELSE outbox[o]]

\* finish(Relayed): the transport said it took the message. Only now is the key recorded as relayed.
Ack(o) ==
    /\ attempt[o] = "appended"
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ outbox' = Ended(o, "relayed")
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

\* finish(Unknown): cut before its answer, appended or not: unknown, never sent again. An attempt cut before it
\* appended may still append (a stray).
Cut(o) ==
    /\ attempt[o] \in {"started", "appended"}
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ outbox' = Ended(o, Unclear)
    /\ strays' = IF attempt[o] = "started" THEN strays \cup {o} ELSE strays
    /\ UNCHANGED <<accepted, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

\* finish(Refused) and finish(NotStarted): nothing was appended (nova-bus refused it, the outside bus was down, or the
\* send could not be started): not sent, never retried, its sender told.
Refuse(o) ==
    /\ attempt[o] = "started"
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ outbox' = Ended(o, IF Mode = "refused_requeued" THEN "pending" ELSE "not_sent")
    /\ refused' = refused \cup {o}
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars

\* The attempt ended but finish could not save its answer: the store still says sending, and no attempt runs. An
\* attempt that had not appended may still append (its answer may have been a cut).
LoseAnswer(o) ==
    /\ attempt[o] \in {"started", "appended"}
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ strays' = IF attempt[o] = "started" THEN strays \cup {o} ELSE strays
    /\ UNCHANGED <<accepted, outbox, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

\* recover on the tick: every message the store says is sending that no attempt runs is unknown, never resent.
\* (recover_in_flight: also one an attempt of this image still runs.)
Orphans == {o \in Out : outbox[o] = "sending" /\ (Mode = "recover_in_flight" \/ attempt[o] = "idle")}
Recover ==
    /\ Orphans # {}
    /\ outbox' = [o \in Out |-> IF o \in Orphans THEN Unclear ELSE outbox[o]]
    /\ UNCHANGED <<accepted, attempt, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

StrayWire(o) ==
    /\ up
    /\ o \in strays
    /\ strays' = strays \ {o}
    /\ outApplied' = [outApplied EXCEPT ![o] = Applied(o)]
    /\ UNCHANGED <<accepted, outbox, attempt>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

StrayEnd(o) ==
    /\ o \in strays
    /\ strays' = strays \ {o}
    /\ UNCHANGED <<accepted, outbox, attempt, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars /\ UNCHANGED refused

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
    /\ UNCHANGED outVars /\ UNCHANGED <<handling, acked, inApplied>> /\ UNCHANGED envVars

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
    /\ UNCHANGED outVars /\ UNCHANGED <<published, acked>> /\ UNCHANGED envVars

\* The acknowledgement, sent only after the commit: the outside bus will not deliver it again.
AckIn(m) ==
    /\ up
    /\ m \in handling
    /\ handling' = handling \ {m}
    /\ acked' = acked \cup {m}
    /\ UNCHANGED outVars /\ UNCHANGED <<published, inApplied>> /\ UNCHANGED envVars

----------------------------------------------------------------------------
\* v2 crashes and starts again: its memory goes, its store stays. An attempt it was watching that had not appended
\* may still append.
Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ attempt' = [o \in Out |-> "idle"]
    /\ strays' = strays \cup {o \in Out : attempt[o] = "started"}
    /\ handling' = {}
    \* recover: a message the store says is sending had its answer lost with the image that sent it.
    /\ outbox' = [o \in Out |-> IF outbox[o] = "sending" THEN Unclear ELSE outbox[o]]
    /\ UNCHANGED <<accepted, refused, outApplied>> /\ UNCHANGED <<published, acked, inApplied>>
    /\ UNCHANGED <<up, outages>>

\* The outside bus goes down (for as long as it likes) and comes back.
Down ==
    /\ up
    /\ outages < MaxOutages
    /\ up' = FALSE
    /\ outages' = outages + 1
    /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED crashes

Up ==
    /\ ~up
    /\ up' = TRUE
    /\ UNCHANGED outVars /\ UNCHANGED inVars /\ UNCHANGED <<crashes, outages>>

Next ==
    \/ \E o \in Out : Accept(o) \/ AcceptAgain(o) \/ Wire(o) \/ Ack(o) \/ Cut(o) \/ Refuse(o)
                      \/ LoseAnswer(o) \/ StrayWire(o) \/ StrayEnd(o)
    \/ Recover
    \/ \E S \in SUBSET Out : StartSet(S)
    \/ \E m \in InMsgs : Publish(m) \/ Deliver(m) \/ AckIn(m)
    \/ Crash \/ Down \/ Up

Spec == Init /\ [][Next]_vars

\* Liveness: the bridge keeps going (Start, Ack, Deliver, AckIn, the bus coming back). Strong fairness on Wire: the bus
\* may go down and come back between a start and its append.
Fairness ==
    /\ \A o \in Out : WF_vars(Start(o)) /\ SF_vars(Wire(o)) /\ SF_vars(Ack(o)) /\ WF_vars(StrayEnd(o))
    /\ \A m \in InMsgs : SF_vars(Deliver(m)) /\ SF_vars(AckIn(m))
    /\ WF_vars(Up) /\ WF_vars(Recover)
LiveSpec == Spec /\ Fairness

----------------------------------------------------------------------------
\* Nothing lost silently: an accepted outbound message is in the outbox until it settles, relayed (and so applied
\* outside), unknown (its sender told it may or may not have arrived) or not sent (its sender told why); an
\* acknowledged inbound message was applied.
OutNothingLost == \A o \in accepted : outbox[o] # "none" /\ (outbox[o] = "relayed" => outApplied[o] >= 1)
InNothingLost == \A m \in acked : inApplied[m] >= 1
NothingLost == OutNothingLost /\ InNothingLost

\* Nothing applied twice: out, appended at most once (the outside bus applies every append); in, applied once.
OutAppliedOnce == \A o \in Out : outApplied[o] <= 1
InAppliedOnce == \A m \in InMsgs : inApplied[m] <= 1
AppliedOnce == OutAppliedOnce /\ InAppliedOnce

\* The relayed key is recorded only after the relay succeeded.
RecordedAfterRelay == \A o \in Out : outbox[o] = "relayed" => outApplied[o] >= 1

\* An attempt v2 watches has its message marked sending: nothing settles a message under a running attempt.
WatchedIsSending == \A o \in Out : attempt[o] # "idle" => outbox[o] = "sending"

\* An AI's sends go one after another.
OnePerSender == \A o, p \in Out : (attempt[o] # "idle" /\ attempt[p] # "idle" /\ Sender(o) = Sender(p)) => o = p

\* A refused message stays not sent: it is never retried.
RefusedStaysNotSent == \A o \in refused : outbox[o] = "not_sent"

\* Only an accepted message is ever relayed or applied outside.
OnlyAccepted == \A o \in Out : (outbox[o] # "none" \/ outApplied[o] > 0) => o \in accepted

\* Every accepted message settles (relayed, unknown or not sent); every published one is applied by v2 and
\* acknowledged.
OutSettles == \A o \in Out : (o \in accepted) ~> (outbox[o] \in {"relayed", "unknown", "not_sent"})
InArrives == \A m \in InMsgs : (m \in published) ~> (m \in acked /\ inApplied[m] = 1)
=============================================================================
