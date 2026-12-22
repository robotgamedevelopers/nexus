------------------------------ MODULE BusBridge ------------------------------
(***************************************************************************)
(* The bridge between v2's bus and the outside message bus (app/bus/      *)
(* bridge.h, roadmap row 6.1 t-sp-bridge): while some AIs run in v2 and   *)
(* the rest still in v1, they message each other through the outside bus  *)
(* (nova-bus), in both directions.                                        *)
(*                                                                         *)
(* Out: v2 to the outside. A send to an outside name is accepted only     *)
(* once it is durable in the bridge's outbox under a stable key           *)
(* (OutsideBridge::enqueue, through BusEngine::send's relay hook). The    *)
(* bridge then relays it (take_due starts attempts; finish ends each with *)
(* Relayed, NotSent or Unknown). The key is recorded as relayed ONLY      *)
(* after the transport said it took the message; NotSent and Unknown     *)
(* leave it pending, to be tried again with the same key. The outside     *)
(* applies a key once (it dedupes by the key the bridge hands it), so a   *)
(* resend after a cut is harmless. An attempt that is cut, or orphaned by *)
(* a crash of v2, may still append later (a stray).                       *)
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
(*                        starts: a failed relay loses the message       *)
(*   fresh_key            a new key per attempt: a resend after a cut    *)
(*                        is applied twice by the outside                *)
(*   no_dedupe            inbound applied without the dedupe check: a    *)
(*                        redelivery is applied twice                    *)
(*   key_without_inbox    the inbound key is the outside id alone: a     *)
(*                        second inbox's message with the same id is     *)
(*                        taken for a duplicate, acknowledged, and lost   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Out,          \* outbound messages (v2 to the outside), by number
          InMsgs,       \* inbound messages (the outside to v2), by number
          InboxOf,      \* [InMsgs -> inbox name]: the v2 inbox it arrives on
          IdOf,         \* [InMsgs -> Nat]: the outside bus's id for it (per inbox)
          MaxCrashes,
          MaxOutages,
          Mode

Modes == {"ok", "record_before_relay", "fresh_key", "no_dedupe", "key_without_inbox"}
ASSUME Mode \in Modes
ASSUME MaxCrashes \in Nat /\ MaxOutages \in Nat
ASSUME \A m1, m2 \in InMsgs : (m1 # m2) => (InboxOf[m1] # InboxOf[m2] \/ IdOf[m1] # IdOf[m2])

\* The main configuration's inbound messages: two inboxes, one id each, the same id on both.
DefaultInboxOf == [m \in InMsgs |-> IF m = 1 THEN "a" ELSE "b"]
DefaultIdOf == [m \in InMsgs |-> 1]

OutboxStates == {"none", "pending", "relayed"}
AttemptStates == {"idle", "started", "appended"}

VARIABLES
    accepted,    \* SUBSET Out: the sender was given a receipt (the outbox commit made)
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

vars == <<accepted, outbox, attempt, strays, outApplied, published, handling, acked, inApplied, up, crashes, outages>>
outVars == <<accepted, outbox, attempt, strays, outApplied>>
inVars == <<published, handling, acked, inApplied>>
envVars == <<up, crashes, outages>>

TypeOK ==
    /\ accepted \subseteq Out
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

\* The outside applies an append whose key it has not seen. With one key per message it applies a message once;
\* with a fresh key per attempt (the fresh_key witness) every append is new to it.
Applied(o) == IF Mode = "fresh_key" \/ outApplied[o] = 0 THEN outApplied[o] + 1 ELSE outApplied[o]

\* A send to an outside name: durable in the outbox, then the receipt.
Accept(o) ==
    /\ outbox[o] = "none"
    /\ outbox' = [outbox EXCEPT ![o] = "pending"]
    /\ accepted' = accepted \cup {o}
    /\ UNCHANGED <<attempt, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars

\* The same key sent again (a retry of a send whose receipt was lost): collapsed onto the first, nothing changes.
AcceptAgain(o) ==
    /\ o \in accepted
    /\ UNCHANGED vars

\* take_due: the pending keys v2 is not already relaying start an attempt each (any non-empty set of them: which are
\* due is the backoff's choice, not modelled).
CanStart(o) == outbox[o] = "pending" /\ attempt[o] = "idle"
StartSet(S) ==
    /\ S # {}
    /\ \A o \in S : CanStart(o)
    /\ attempt' = [o \in Out |-> IF o \in S THEN "started" ELSE attempt[o]]
    /\ outbox' = IF Mode = "record_before_relay"
                 THEN [o \in Out |-> IF o \in S THEN "relayed" ELSE outbox[o]]
                 ELSE outbox
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars
\* With record_before_relay the outbox already says relayed when the attempt starts.
Start(o) == StartSet({o})

\* The transport appends the message to the outside bus.
Wire(o) ==
    /\ up
    /\ attempt[o] = "started"
    /\ attempt' = [attempt EXCEPT ![o] = "appended"]
    /\ outApplied' = [outApplied EXCEPT ![o] = Applied(o)]
    /\ UNCHANGED <<accepted, outbox, strays>> /\ UNCHANGED inVars /\ UNCHANGED envVars

\* finish(Relayed): the transport said it took the message. Only now is the key recorded as relayed.
Ack(o) ==
    /\ attempt[o] = "appended"
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ outbox' = [outbox EXCEPT ![o] = "relayed"]
    /\ UNCHANGED <<accepted, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars

\* finish(NotSent): refused before anything was appended (the outside bus down, nova-bus refused). Stays pending.
Fail(o) ==
    /\ attempt[o] = "started"
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ UNCHANGED <<accepted, outbox, strays, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars

\* finish(Unknown): cut before its answer, appended or not. Stays pending; an attempt cut before it appended may
\* still append (a stray).
Cut(o) ==
    /\ attempt[o] \in {"started", "appended"}
    /\ attempt' = [attempt EXCEPT ![o] = "idle"]
    /\ strays' = IF attempt[o] = "started" THEN strays \cup {o} ELSE strays
    /\ UNCHANGED <<accepted, outbox, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars

StrayWire(o) ==
    /\ up
    /\ o \in strays
    /\ strays' = strays \ {o}
    /\ outApplied' = [outApplied EXCEPT ![o] = Applied(o)]
    /\ UNCHANGED <<accepted, outbox, attempt>> /\ UNCHANGED inVars /\ UNCHANGED envVars

StrayEnd(o) ==
    /\ o \in strays
    /\ strays' = strays \ {o}
    /\ UNCHANGED <<accepted, outbox, attempt, outApplied>> /\ UNCHANGED inVars /\ UNCHANGED envVars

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
\* v2 crashes: its memory goes, its store stays. An attempt it was watching that had not appended may still append.
Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ attempt' = [o \in Out |-> "idle"]
    /\ strays' = strays \cup {o \in Out : attempt[o] = "started"}
    /\ handling' = {}
    /\ UNCHANGED <<accepted, outbox, outApplied>> /\ UNCHANGED <<published, acked, inApplied>>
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
    \/ \E o \in Out : Accept(o) \/ AcceptAgain(o) \/ Wire(o) \/ Ack(o) \/ Fail(o) \/ Cut(o)
                      \/ StrayWire(o) \/ StrayEnd(o)
    \/ \E S \in SUBSET Out : StartSet(S)
    \/ \E m \in InMsgs : Publish(m) \/ Deliver(m) \/ AckIn(m)
    \/ Crash \/ Down \/ Up

Spec == Init /\ [][Next]_vars

\* Liveness: the bridge keeps trying (Start, Ack, Deliver, AckIn, the bus coming back); a relay that keeps being
\* refused or cut is answered, in the end, by one that gets through (strong fairness on Wire and Ack).
Fairness ==
    /\ \A o \in Out : WF_vars(Start(o)) /\ SF_vars(Wire(o)) /\ SF_vars(Ack(o)) /\ WF_vars(StrayEnd(o))
    /\ \A m \in InMsgs : SF_vars(Deliver(m)) /\ SF_vars(AckIn(m))
    /\ WF_vars(Up)
LiveSpec == Spec /\ Fairness

----------------------------------------------------------------------------
\* Nothing lost: an accepted outbound message is still pending in the outbox, or the outside applied it; an
\* acknowledged inbound message was applied by v2.
OutNothingLost == \A o \in accepted : outbox[o] = "pending" \/ outApplied[o] >= 1
InNothingLost == \A m \in acked : inApplied[m] >= 1
NothingLost == OutNothingLost /\ InNothingLost

\* Nothing applied twice, either way.
OutAppliedOnce == \A o \in Out : outApplied[o] <= 1
InAppliedOnce == \A m \in InMsgs : inApplied[m] <= 1
AppliedOnce == OutAppliedOnce /\ InAppliedOnce

\* The relayed key is recorded only after the relay succeeded.
RecordedAfterRelay == \A o \in Out : outbox[o] = "relayed" => outApplied[o] >= 1

\* Only an accepted message is ever relayed or applied outside.
OnlyAccepted == \A o \in Out : (outbox[o] # "none" \/ outApplied[o] > 0) => o \in accepted

\* Every accepted message reaches the outside and is recorded as relayed; every published one is applied by v2
\* and acknowledged.
OutArrives == \A o \in Out : (o \in accepted) ~> (outbox[o] = "relayed" /\ outApplied[o] = 1)
InArrives == \A m \in InMsgs : (m \in published) ~> (m \in acked /\ inApplied[m] = 1)
=============================================================================
