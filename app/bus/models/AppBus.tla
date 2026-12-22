------------------------------- MODULE AppBus -------------------------------
(***************************************************************************)
(* Engine Layer A9: Native Durable Bus (app/bus/)                          *)
(* Covers durable delivery, wake failure/reconcile preservation, duty      *)
(* gating (on/available/off + human prompts), secret scan gating before    *)
(* storage/delivery, keyed scheduled timer replacement, and atomic CAS     *)
(* single-winner board take, and one-way archiving: closing a session     *)
(* archives it, and no close ever brings back an archived session; only   *)
(* an explicit Restore may (BusEngine has none today).                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS AIs, Sessions, Owner, Keys, BoardNotes, MaxMsgs, MaxCrashes, Mode, Tabs

Modes == {"ok", "silentlylost", "doubletake", "midturnavailable", "deliverwhileoff", "secretmessage", "stackscheduled", "closerestores", "migratedrop", "dispatchbehind"}
DefaultOwner == [s \in Sessions |-> IF s = 1 THEN "a" ELSE "b"]
ASSUME Mode \in Modes
ASSUME \A s \in Sessions : Owner[s] \in AIs
ASSUME MaxMsgs \in Nat /\ MaxCrashes \in Nat
\* Tabs: further sessions, without mail, that are opened and closed (archived); disjoint from Sessions.
ASSUME Tabs \cap Sessions = {}

Duties == {"on", "available", "off"}
MsgStates == {"unused", "queued", "held", "pending", "delivered", "wake_failed", "unknown", "lost"}

VARIABLES
    duty,                   \* [AIs -> Duties]
    turn,                   \* [Sessions -> BOOLEAN]
    crashes,                \* 0..MaxCrashes
    msgCount,               \* 0..MaxMsgs
    msgTo,                  \* [1..MaxMsgs -> Sessions]
    msgState,               \* [1..MaxMsgs -> MsgStates]
    msgClean,               \* [1..MaxMsgs -> BOOLEAN]
    msgTurns,               \* [1..MaxMsgs -> 0..2]
    schedCount,             \* [AIs \X Keys -> 0..2]
    boardOpen,              \* [BoardNotes -> BOOLEAN]
    boardChecked,           \* [BoardNotes -> SUBSET AIs]
    boardTakers,            \* [BoardNotes -> SUBSET AIs]
    midTurnDeliveredAvail,  \* ghost BOOLEAN
    deliveredWhileOff,      \* ghost BOOLEAN
    archived,               \* [Tabs -> BOOLEAN], SessionEndpoint.archived
    closed,                 \* ghost SUBSET Tabs: closed and not since explicitly restored
    legacyBlob,             \* BOOLEAN: TRUE while legacy single-blob bus_state has not been migrated
    lostOnMigrate,          \* ghost BOOLEAN: TRUE if MigrateLegacy dropped an existing message
    msgBatch                \* history [1..MaxMsgs -> SUBSET 1..MaxMsgs]: the batch a pending message was taken in, else {}

vars == <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns,
          schedCount, boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff,
          archived, closed, legacyBlob, lostOnMigrate, msgBatch>>
tabVars == <<archived, closed, legacyBlob, lostOnMigrate>>
migVars == <<legacyBlob, lostOnMigrate>>

TypeOK ==
    /\ duty \in [AIs -> Duties]
    /\ turn \in [Sessions -> BOOLEAN]
    /\ crashes \in 0..MaxCrashes
    /\ msgCount \in 0..MaxMsgs
    /\ msgTo \in [1..MaxMsgs -> Sessions]
    /\ msgState \in [1..MaxMsgs -> MsgStates]
    /\ msgClean \in [1..MaxMsgs -> BOOLEAN]
    /\ msgTurns \in [1..MaxMsgs -> 0..2]
    /\ schedCount \in [AIs \X Keys -> 0..2]
    /\ boardOpen \in [BoardNotes -> BOOLEAN]
    /\ \A n \in BoardNotes : boardChecked[n] \subseteq AIs /\ boardTakers[n] \subseteq AIs
    /\ midTurnDeliveredAvail \in BOOLEAN
    /\ deliveredWhileOff \in BOOLEAN
    /\ archived \in [Tabs -> BOOLEAN]
    /\ closed \subseteq Tabs
    /\ legacyBlob \in BOOLEAN
    /\ lostOnMigrate \in BOOLEAN
    /\ msgBatch \in [1..MaxMsgs -> SUBSET (1..MaxMsgs)]

Init ==
    /\ duty = [a \in AIs |-> "on"]
    /\ turn = [s \in Sessions |-> FALSE]
    /\ crashes = 0
    /\ msgCount = 0
    /\ msgTo = [m \in 1..MaxMsgs |-> CHOOSE s \in Sessions : TRUE]
    /\ msgState = [m \in 1..MaxMsgs |-> "unused"]
    /\ msgClean = [m \in 1..MaxMsgs |-> TRUE]
    /\ msgTurns = [m \in 1..MaxMsgs |-> 0]
    /\ schedCount = [p \in AIs \X Keys |-> 0]
    /\ boardOpen = [n \in BoardNotes |-> FALSE]
    /\ boardChecked = [n \in BoardNotes |-> {}]
    /\ boardTakers = [n \in BoardNotes |-> {}]
    /\ midTurnDeliveredAvail = FALSE
    /\ deliveredWhileOff = FALSE
    /\ archived = [t \in Tabs |-> FALSE]
    /\ closed = {}
    /\ legacyBlob = TRUE
    /\ lostOnMigrate = FALSE
    /\ msgBatch = [m \in 1..MaxMsgs |-> {}]

SendClean(s) ==
    /\ msgCount < MaxMsgs
    /\ LET m == msgCount + 1
           st == IF duty[Owner[s]] = "off" THEN "held" ELSE "queued"
       IN /\ msgCount' = m
          /\ msgTo' = [msgTo EXCEPT ![m] = s]
          /\ msgState' = [msgState EXCEPT ![m] = st]
          /\ msgClean' = [msgClean EXCEPT ![m] = TRUE]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgTurns, schedCount, boardOpen, boardChecked, boardTakers,
                 midTurnDeliveredAvail, deliveredWhileOff>>

SendSecret(s) ==
    /\ Mode = "secretmessage"
    /\ msgCount < MaxMsgs
    /\ LET m == msgCount + 1
       IN /\ msgCount' = m
          /\ msgTo' = [msgTo EXCEPT ![m] = s]
          /\ msgState' = [msgState EXCEPT ![m] = "queued"]
          /\ msgClean' = [msgClean EXCEPT ![m] = FALSE]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgTurns, schedCount, boardOpen, boardChecked, boardTakers,
                 midTurnDeliveredAvail, deliveredWhileOff>>

\* The messages of session s taken in a batch whose turn is not yet confirmed (TakenPending).
Unconfirmed(s) == {m \in 1..msgCount : msgTo[m] = s /\ msgState[m] = "pending"}

DispatchSet(s, M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgTo[m] = s /\ msgState[m] \in {"queued", "wake_failed"}
    \* BusEngine::dispatch_session: "Keep each session's next batch behind its unconfirmed batch" (bus_test
    \* "FIFO newer batch waits behind pending delivery"). Mode "dispatchbehind" is its reversed witness.
    /\ (Unconfirmed(s) = {} \/ Mode = "dispatchbehind")
    /\ LET a == Owner[s]
           isOff == duty[a] = "off"
           isMidAvail == (duty[a] = "available" /\ turn[s])
       IN /\ (~isOff \/ Mode = "deliverwhileoff")
          /\ (~isMidAvail \/ Mode = "midturnavailable")
          /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "pending" ELSE msgState[m]]
          /\ turn' = [turn EXCEPT ![s] = TRUE]
          /\ midTurnDeliveredAvail' = (midTurnDeliveredAvail \/ isMidAvail)
          /\ deliveredWhileOff' = (deliveredWhileOff \/ isOff)
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers>>

DeliverSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending" /\ msgTurns[m] = 0
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "delivered" ELSE msgState[m]]
    /\ msgTurns' = [m \in 1..MaxMsgs |-> IF m \in M THEN 1 ELSE msgTurns[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

WakeFailSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] \in {"queued", "pending"}
    /\ LET nxt == IF Mode = "silentlylost" THEN "lost" ELSE "wake_failed"
       IN msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN nxt ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

ReconcileNegSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "queued" ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

MarkUnknownSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "unknown" ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Dispatch(m) == DispatchSet(msgTo[m], {m})
DeliverPending(m) == DeliverSet({m})
WakeFail(m) == WakeFailSet({m})
ReconcileNegative(m) == ReconcileNegSet({m})
MarkUnknown(m) == MarkUnknownSet({m})

SetDuty(a, d) ==
    /\ duty[a] # d
    /\ duty' = [duty EXCEPT ![a] = d]
    /\ msgState' = IF d # "off"
                   THEN [m \in 1..MaxMsgs |-> IF m <= msgCount /\ Owner[msgTo[m]] = a /\ msgState[m] = "held"
                                               THEN "queued" ELSE msgState[m]]
                   ELSE [m \in 1..MaxMsgs |-> IF m <= msgCount /\ Owner[msgTo[m]] = a /\ msgState[m] \in {"queued", "wake_failed"}
                                               THEN "held" ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

HumanPrompt(s) ==
    /\ ~turn[s]
    /\ turn' = [turn EXCEPT ![s] = TRUE]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

EndTurn(s) ==
    /\ turn[s]
    /\ turn' = [turn EXCEPT ![s] = FALSE]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Schedule(a, k) ==
    /\ IF schedCount[a, k] = 0
       THEN schedCount' = [schedCount EXCEPT ![a, k] = 1]
       ELSE IF Mode = "stackscheduled" /\ schedCount[a, k] < 2
            THEN schedCount' = [schedCount EXCEPT ![a, k] = schedCount[a, k] + 1]
            ELSE schedCount' = schedCount
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

CancelScheduled(a, k) ==
    /\ schedCount[a, k] > 0
    /\ schedCount' = [schedCount EXCEPT ![a, k] = 0]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

BoardPost(n) ==
    /\ ~boardOpen[n]
    /\ boardTakers[n] = {}
    /\ boardOpen' = [boardOpen EXCEPT ![n] = TRUE]
    /\ boardChecked' = [boardChecked EXCEPT ![n] = {}]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

BoardCheck(a, n) ==
    /\ Mode = "doubletake"
    /\ boardOpen[n]
    /\ a \notin boardChecked[n]
    /\ boardChecked' = [boardChecked EXCEPT ![n] = boardChecked[n] \cup {a}]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardOpen, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

BoardTake(a, n) ==
    /\ IF Mode = "doubletake"
       THEN /\ a \in boardChecked[n]
            /\ boardOpen' = [boardOpen EXCEPT ![n] = FALSE]
            /\ boardTakers' = [boardTakers EXCEPT ![n] = boardTakers[n] \cup {a}]
       ELSE /\ boardOpen[n]
            /\ boardTakers[n] = {}
            /\ boardOpen' = [boardOpen EXCEPT ![n] = FALSE]
            /\ boardTakers' = [boardTakers EXCEPT ![n] = {a}]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardChecked, midTurnDeliveredAvail, deliveredWhileOff>>

Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ turn' = [s \in Sessions |-> FALSE]
    /\ IF Mode = "silentlylost"
       THEN msgState' = [m \in 1..MaxMsgs |-> IF msgState[m] \in {"queued", "held"} THEN "lost" ELSE msgState[m]]
       ELSE msgState' = msgState
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* BusEngine::archive_session, what closing a tab does: the closed session is archived (a repeat close is a
\* no-op) and no other session's archived flag moves. Mode "closerestores" is v1's shape, reversed: the close
\* also brings back the AI's other archived sessions.
CloseTab(t) ==
    /\ archived' = [u \in Tabs |-> IF u = t THEN TRUE
                                    ELSE IF Mode = "closerestores" THEN FALSE ELSE archived[u]]
    /\ closed' = closed \cup {t}
    /\ UNCHANGED migVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* The one way back: an explicit, named restore. BusEngine has none (load_session was removed); a restore
\* added later must be its own call, never reached from a close.
Restore(t) ==
    /\ archived[t]
    /\ archived' = [archived EXCEPT ![t] = FALSE]
    /\ closed' = closed \ {t}
    /\ UNCHANGED migVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* One-time atomic migration from legacy single-blob bus_state to per-record keyed storage.
\* Mode "migratedrop" is the reversed witness: migration drops an existing message.
MigrateLegacy ==
    /\ legacyBlob
    /\ legacyBlob' = FALSE
    /\ IF Mode = "migratedrop" /\ msgCount > 0
       THEN /\ msgState' = [msgState EXCEPT ![msgCount] = "lost"]
            /\ lostOnMigrate' = TRUE
       ELSE /\ msgState' = msgState
            /\ lostOnMigrate' = lostOnMigrate
    /\ UNCHANGED <<archived, closed>>
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Stutter == UNCHANGED vars

\* msgBatch is a history variable: no action reads it. The step that makes messages pending names their batch by
\* the set it took, and a message no longer pending goes back to {}. The name is unique among live batches: a
\* message named S is in S, so a later batch with the same set S retook every one of them (a least-message name
\* was not: take {1,2}, requeue 1, take {1}, and both live batches were named 1). The name adds states only where a
\* batch was partly settled; most of what this guard's change added to the state space is Next's multi-message
\* DispatchSet, as it should be. It is set here, beside Next, so that no action carries it.
NewlyTaken == {m \in 1..MaxMsgs : msgState[m] # "pending" /\ msgState'[m] = "pending"}
BatchStep ==
    msgBatch' = [m \in 1..MaxMsgs |->
                    IF msgState'[m] # "pending" THEN {}
                    ELSE IF m \in NewlyTaken THEN NewlyTaken
                    ELSE msgBatch[m]]

Next ==
    \/ \E s \in Sessions : SendClean(s) \/ SendSecret(s) \/ HumanPrompt(s) \/ EndTurn(s)
    \/ \E m \in 1..MaxMsgs : Dispatch(m) \/ DeliverPending(m) \/ WakeFail(m) \/ ReconcileNegative(m) \/ MarkUnknown(m)
    \/ \E s \in Sessions, M \in SUBSET (1..MaxMsgs) : DispatchSet(s, M)
    \/ \E a \in AIs, d \in Duties : SetDuty(a, d)
    \/ \E a \in AIs, k \in Keys : Schedule(a, k) \/ CancelScheduled(a, k)
    \/ \E n \in BoardNotes : BoardPost(n) \/ \E a \in AIs : BoardCheck(a, n) \/ BoardTake(a, n)
    \/ \E t \in Tabs : CloseTab(t) \/ Restore(t)
    \/ MigrateLegacy
    \/ Crash
    \/ Stutter

Spec == Init /\ [][Next /\ BatchStep]_vars

NeverSilentlyLost == \A m \in 1..MaxMsgs : (m <= msgCount) => msgState[m] # "lost"
OneTaker == \A n \in BoardNotes : Cardinality(boardTakers[n]) <= 1
AvailableNoMidTurn == ~midTurnDeliveredAvail
NoneWhileOff == ~deliveredWhileOff
NoUnredactedSecret == \A m \in 1..MaxMsgs : (m <= msgCount) => msgClean[m] = TRUE
NoStackedScheduled == \A a \in AIs, k \in Keys : schedCount[a, k] <= 1
OneTurnPerMessage == \A m \in 1..MaxMsgs : msgTurns[m] <= 1
\* A session archived stays archived unless an explicit Restore: no close brings one back.
ArchivedStaysArchived == \A t \in closed : archived[t]
NoMessageLostOnMigrate == ~lostOnMigrate
\* At most one unconfirmed batch per session: every message of a session awaiting confirmation was taken together.
OneUnconfirmedBatch == \A s \in Sessions : \A m, k \in Unconfirmed(s) : msgBatch[m] = msgBatch[k]

=============================================================================
