------------------------------- MODULE AppBus -------------------------------
(***************************************************************************)
(* Engine Layer A9: Native Durable Bus (app/bus/)                          *)
(* Covers durable delivery, wake failure/reconcile preservation, duty      *)
(* gating (on/available/off + human prompts), secret scan gating before    *)
(* storage/delivery, keyed scheduled timer replacement, and atomic CAS     *)
(* single-winner board take, and one-way archiving: closing a session     *)
(* archives it, and no close ever brings back an archived session; only   *)
(* an explicit Restore may (BusEngine has none today).                    *)
(* At most once into a turn (state.md H3): a message handed to a turn    *)
(* stays pending however long that turn runs; only the driver's end      *)
(* (reconcile: delivered, unknown, or a probe-confirmed not-taken) or    *)
(* its confirm moves it, as v1 writes a prompt at most once and never    *)
(* sends it again (src/server/supervisor.h). Mode "leaserequeue" is the  *)
(* reversed witness: the old 10-minute lease put a pending message back  *)
(* in the queue while its turn still ran, and it was given twice.        *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS AIs, Sessions, Owner, Keys, BoardNotes, MaxMsgs, MaxCrashes, Mode, Tabs

Modes == {"ok", "silentlylost", "doubletake", "midturnavailable", "deliverwhileoff", "secretmessage", "stackscheduled", "closerestores", "migratedrop", "leaserequeue"}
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
    msgInTurn,              \* [1..MaxMsgs -> BOOLEAN]: this attempt's turn has taken the message in (unseen by the bus)
    msgTaken                \* ghost [1..MaxMsgs -> 0..2]: how many turns took the message in

vars == <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns,
          schedCount, boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff,
          archived, closed, legacyBlob, lostOnMigrate, msgInTurn, msgTaken>>
tabVars == <<archived, closed, legacyBlob, lostOnMigrate, msgInTurn, msgTaken>>
takeVars == <<msgInTurn, msgTaken>>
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
    /\ msgInTurn \in [1..MaxMsgs -> BOOLEAN]
    /\ msgTaken \in [1..MaxMsgs -> 0..2]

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
    /\ msgInTurn = [m \in 1..MaxMsgs |-> FALSE]
    /\ msgTaken = [m \in 1..MaxMsgs |-> 0]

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
          /\ msgInTurn' = [m \in 1..MaxMsgs |-> IF m \in M THEN FALSE ELSE msgInTurn[m]]
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate, msgTaken>>
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers>>

DeliverSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending" /\ msgTurns[m] = 0
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "delivered" ELSE msgState[m]]
    /\ msgTurns' = [m \in 1..MaxMsgs |-> IF m \in M THEN 1 ELSE msgTurns[m]]
    /\ msgInTurn' = [m \in 1..MaxMsgs |-> IF m \in M THEN TRUE ELSE msgInTurn[m]]
    /\ msgTaken' = [m \in 1..MaxMsgs |-> IF m \in M /\ ~msgInTurn[m] THEN msgTaken[m] + 1 ELSE msgTaken[m]]
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate>>
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

WakeFailSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "queued" \/ (msgState[m] = "pending" /\ ~msgInTurn[m])
    /\ LET nxt == IF Mode = "silentlylost" THEN "lost" ELSE "wake_failed"
       IN msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN nxt ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

ReconcileNegSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending" /\ ~msgInTurn[m]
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

\* The recipient's turn takes a pending message in: the harness has it, whether or not the bus hears so yet (the
\* confirm may come late, or never, as when the driver dies first). Hidden from the bus, so no trace step names it.
TakeIntoTurn(m) ==
    /\ m <= msgCount
    /\ msgState[m] = "pending"
    /\ ~msgInTurn[m]
    /\ msgTaken[m] < 2
    /\ msgInTurn' = [msgInTurn EXCEPT ![m] = TRUE]
    /\ msgTaken' = [msgTaken EXCEPT ![m] = msgTaken[m] + 1]
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate>>
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* The old BusEngine::requeue_expired_pending_locked, reversed: past the 10-minute lease a pending message went back
\* to the queue whatever its turn had done, and the next dispatch gave it to a turn again. BusEngine has no lease now.
LeaseExpire(m) ==
    /\ Mode = "leaserequeue"
    /\ m <= msgCount
    /\ msgState[m] = "pending"
    /\ msgState' = [msgState EXCEPT ![m] = "queued"]
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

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
    /\ UNCHANGED takeVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* The one way back: an explicit, named restore. BusEngine has none (load_session was removed); a restore
\* added later must be its own call, never reached from a close.
Restore(t) ==
    /\ archived[t]
    /\ archived' = [archived EXCEPT ![t] = FALSE]
    /\ closed' = closed \ {t}
    /\ UNCHANGED migVars
    /\ UNCHANGED takeVars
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
    /\ UNCHANGED <<archived, closed, msgInTurn, msgTaken>>
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Stutter == UNCHANGED vars

Next ==
    \/ \E s \in Sessions : SendClean(s) \/ SendSecret(s) \/ HumanPrompt(s) \/ EndTurn(s)
    \/ \E m \in 1..MaxMsgs : Dispatch(m) \/ DeliverPending(m) \/ WakeFail(m) \/ ReconcileNegative(m) \/ MarkUnknown(m)
                              \/ TakeIntoTurn(m) \/ LeaseExpire(m)
    \/ \E a \in AIs, d \in Duties : SetDuty(a, d)
    \/ \E a \in AIs, k \in Keys : Schedule(a, k) \/ CancelScheduled(a, k)
    \/ \E n \in BoardNotes : BoardPost(n) \/ \E a \in AIs : BoardCheck(a, n) \/ BoardTake(a, n)
    \/ \E t \in Tabs : CloseTab(t) \/ Restore(t)
    \/ MigrateLegacy
    \/ Crash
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
\* state.md H3: each message is taken into a turn at most once, however long a turn runs.
AtMostOnceIntoTurn == \A m \in 1..MaxMsgs : msgTaken[m] <= 1

=============================================================================
