------------------------------- MODULE AppBus -------------------------------
(***************************************************************************)
(* Engine Layer A9: Native Durable Bus (app/bus/)                          *)
(* Covers durable delivery, wake failure/reconcile preservation, duty      *)
(* gating (on/available/off + human prompts), secret scan gating before    *)
(* storage/delivery, keyed scheduled timer replacement, and atomic CAS     *)
(* single-winner board take, and one-way archiving: closing a session     *)
(* archives it, and no close ever brings back an archived session; only   *)
(* an explicit Restore may (BusEngine has none today).                    *)
(* Row 3.8 (BUS-9): a send whose store commit fails for good             *)
(* (SendRefused) or with an uncertain outcome (SendUncertain, durable yet  *)
(* not told Ok) stops the engine (fail stop, as v1): nothing happens until *)
(* the restart (Crash). The sender is never told "refused" for a message   *)
(* the store holds, so it does not send it again.                          *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS AIs, Sessions, Owner, Keys, BoardNotes, MaxMsgs, MaxCrashes, Mode, Tabs

Modes == {"ok", "silentlylost", "doubletake", "midturnavailable", "deliverwhileoff", "secretmessage", "stackscheduled", "closerestores", "migratedrop",
          "uncertainasrefused"}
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
    sendLog,                \* ghost sequence of [told, slot] for each failed send: what its sender was told, and
                            \* the message slot it landed in (0: nothing landed)
    stopped                 \* BOOLEAN: the engine failed stop on a failed commit; only a restart (Crash) follows

vars == <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns,
          schedCount, boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff,
          archived, closed, legacyBlob, lostOnMigrate, sendLog, stopped>>
\* sendLog rides in both groups: only the failed sends and MigrateLegacy name it apart. stopped is Next's.
tabVars == <<archived, closed, legacyBlob, lostOnMigrate, sendLog>>
migVars == <<legacyBlob, lostOnMigrate, sendLog>>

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
    /\ \A i \in 1..Len(sendLog) : sendLog[i].told \in {"refused", "uncertain"} /\ sendLog[i].slot \in 0..MaxMsgs
    /\ stopped \in BOOLEAN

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
    /\ sendLog = <<>>
    /\ stopped = FALSE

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

\* A send's commit failed for good (store Failed: the log was cut back, nothing landed): the sender is told refused
\* (store_failed) and the engine fails stop. Bounded by MaxMsgs failed sends, and only while a restart is left.
SendRefused(s) ==
    /\ Len(sendLog) < MaxMsgs
    /\ crashes < MaxCrashes
    /\ sendLog' = Append(sendLog, [told |-> "refused", slot |-> 0])
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate>>
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* The send's commit reached the store's synced log and its final directory sync failed (store Uncertain): the
\* message is durable, but the sender is not told Ok. It is told the outcome is uncertain, with the id the message
\* has (A2StoreBusBackend answers store_uncertain, BusEngine::send stage Unknown), and the engine fails stop; the
\* restart (Crash) reopens the store, where the message is. Mode "uncertainasrefused" is the reversed witness: told
\* refused, as before row 3.8, so the sender sends it again and the AI gets it twice.
SendUncertain(s) ==
    /\ msgCount < MaxMsgs
    /\ Len(sendLog) < MaxMsgs
    /\ crashes < MaxCrashes
    /\ LET m == msgCount + 1
           st == IF duty[Owner[s]] = "off" THEN "held" ELSE "queued"
       IN /\ msgCount' = m
          /\ msgTo' = [msgTo EXCEPT ![m] = s]
          /\ msgState' = [msgState EXCEPT ![m] = st]
          /\ msgClean' = [msgClean EXCEPT ![m] = TRUE]
          /\ sendLog' = Append(sendLog, [told |-> IF Mode = "uncertainasrefused" THEN "refused" ELSE "uncertain",
                                          slot |-> m])
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate>>
    /\ UNCHANGED <<duty, turn, crashes, msgTurns, schedCount, boardOpen, boardChecked, boardTakers,
                 midTurnDeliveredAvail, deliveredWhileOff>>

DispatchSet(s, M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgTo[m] = s /\ msgState[m] \in {"queued", "wake_failed"}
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
    \* RefusedMeansAbsent is judged when the sender is told, which is before the restart; a refused send's slot is
    \* 0 for good, so forgetting the log here loses nothing and keeps the space after a restart one.
    /\ sendLog' = <<>>
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate>>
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
    /\ UNCHANGED <<archived, closed, sendLog>>
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Stutter == UNCHANGED vars

Live ==
    \/ \E s \in Sessions : SendClean(s) \/ SendSecret(s) \/ HumanPrompt(s) \/ EndTurn(s)
    \/ \E m \in 1..MaxMsgs : Dispatch(m) \/ DeliverPending(m) \/ WakeFail(m) \/ ReconcileNegative(m) \/ MarkUnknown(m)
    \/ \E a \in AIs, d \in Duties : SetDuty(a, d)
    \/ \E a \in AIs, k \in Keys : Schedule(a, k) \/ CancelScheduled(a, k)
    \/ \E n \in BoardNotes : BoardPost(n) \/ \E a \in AIs : BoardCheck(a, n) \/ BoardTake(a, n)
    \/ \E t \in Tabs : CloseTab(t) \/ Restore(t)
    \/ MigrateLegacy

\* Fail stop (row 3.8): a failed send's commit stops the engine; nothing else happens until the restart.
FailedSend == \E s \in Sessions : SendRefused(s) \/ SendUncertain(s)

Next ==
    \/ ~stopped /\ Live /\ UNCHANGED stopped
    \/ ~stopped /\ FailedSend /\ stopped' = TRUE
    \/ Crash /\ stopped' = FALSE
    \/ Stutter

Spec == Init /\ [][Next]_vars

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
\* A sender told its send was refused has no message in the store: a resend cannot make it twice.
RefusedMeansAbsent ==
    \A i \in 1..Len(sendLog) :
        sendLog[i].told = "refused" => (sendLog[i].slot = 0 \/ msgState[sendLog[i].slot] = "unused")

=============================================================================
