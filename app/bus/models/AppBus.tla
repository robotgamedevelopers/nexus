------------------------------- MODULE AppBus -------------------------------
(***************************************************************************)
(* Engine Layer A9: Native Durable Bus (app/bus/)                          *)
(* Covers durable delivery, wake failure/reconcile preservation, duty      *)
(* gating (on/available/off + human prompts), secret scan gating before    *)
(* storage/delivery, keyed scheduled timer replacement, and atomic CAS     *)
(* single-winner board take.                                               *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS AIs, Sessions, Owner, Keys, BoardNotes, MaxMsgs, MaxCrashes, Mode

Modes == {"ok", "silentlylost", "doubletake", "midturnavailable", "deliverwhileoff", "secretmessage", "stackscheduled"}
DefaultOwner == [s \in Sessions |-> IF s = 1 THEN "a" ELSE "b"]
ASSUME Mode \in Modes
ASSUME \A s \in Sessions : Owner[s] \in AIs
ASSUME MaxMsgs \in Nat /\ MaxCrashes \in Nat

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
    deliveredWhileOff       \* ghost BOOLEAN

vars == <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns,
          schedCount, boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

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

SendClean(s) ==
    /\ msgCount < MaxMsgs
    /\ LET m == msgCount + 1
           st == IF duty[Owner[s]] = "off" THEN "held" ELSE "queued"
       IN /\ msgCount' = m
          /\ msgTo' = [msgTo EXCEPT ![m] = s]
          /\ msgState' = [msgState EXCEPT ![m] = st]
          /\ msgClean' = [msgClean EXCEPT ![m] = TRUE]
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
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers>>

DeliverSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending" /\ msgTurns[m] = 0
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "delivered" ELSE msgState[m]]
    /\ msgTurns' = [m \in 1..MaxMsgs |-> IF m \in M THEN 1 ELSE msgTurns[m]]
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

WakeFailSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] \in {"queued", "pending"}
    /\ LET nxt == IF Mode = "silentlylost" THEN "lost" ELSE "wake_failed"
       IN msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN nxt ELSE msgState[m]]
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

ReconcileNegSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "queued" ELSE msgState[m]]
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

MarkUnknownSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "unknown" ELSE msgState[m]]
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
    /\ UNCHANGED <<turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

HumanPrompt(s) ==
    /\ ~turn[s]
    /\ turn' = [turn EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

EndTurn(s) ==
    /\ turn[s]
    /\ turn' = [turn EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Schedule(a, k) ==
    /\ IF schedCount[a, k] = 0
       THEN schedCount' = [schedCount EXCEPT ![a, k] = 1]
       ELSE IF Mode = "stackscheduled" /\ schedCount[a, k] < 2
            THEN schedCount' = [schedCount EXCEPT ![a, k] = schedCount[a, k] + 1]
            ELSE schedCount' = schedCount
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

CancelScheduled(a, k) ==
    /\ schedCount[a, k] > 0
    /\ schedCount' = [schedCount EXCEPT ![a, k] = 0]
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

BoardPost(n) ==
    /\ ~boardOpen[n]
    /\ boardTakers[n] = {}
    /\ boardOpen' = [boardOpen EXCEPT ![n] = TRUE]
    /\ boardChecked' = [boardChecked EXCEPT ![n] = {}]
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

BoardCheck(a, n) ==
    /\ Mode = "doubletake"
    /\ boardOpen[n]
    /\ a \notin boardChecked[n]
    /\ boardChecked' = [boardChecked EXCEPT ![n] = boardChecked[n] \cup {a}]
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
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardChecked, midTurnDeliveredAvail, deliveredWhileOff>>

Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ turn' = [s \in Sessions |-> FALSE]
    /\ IF Mode = "silentlylost"
       THEN msgState' = [m \in 1..MaxMsgs |-> IF msgState[m] \in {"queued", "held"} THEN "lost" ELSE msgState[m]]
       ELSE msgState' = msgState
    /\ UNCHANGED <<duty, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

Stutter == UNCHANGED vars

Next ==
    \/ \E s \in Sessions : SendClean(s) \/ SendSecret(s) \/ HumanPrompt(s) \/ EndTurn(s)
    \/ \E m \in 1..MaxMsgs : Dispatch(m) \/ DeliverPending(m) \/ WakeFail(m) \/ ReconcileNegative(m) \/ MarkUnknown(m)
    \/ \E a \in AIs, d \in Duties : SetDuty(a, d)
    \/ \E a \in AIs, k \in Keys : Schedule(a, k) \/ CancelScheduled(a, k)
    \/ \E n \in BoardNotes : BoardPost(n) \/ \E a \in AIs : BoardCheck(a, n) \/ BoardTake(a, n)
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

=============================================================================
