------------------------------- MODULE AppBus -------------------------------
(***************************************************************************)
(* Engine Layer A9: Native Durable Bus (app/bus/)                          *)
(* Covers durable delivery, wake failure/reconcile preservation, duty      *)
(* gating (on/available/off + human prompts), secret scan gating before    *)
(* storage/delivery, keyed scheduled timer replacement, and atomic CAS     *)
(* single-winner board take, and one-way archiving: closing a session     *)
(* archives it, and no close ever brings back an archived session; only   *)
(* an explicit Restore may (BusEngine has none today).                    *)
(* Row 3.8 (after commit): a delivery's finish commit can be refused      *)
(* after the driver took the turn (FinishFailsSet); the bus keeps that    *)
(* answer and records it later (RecordFinishSet), so the tab is not held  *)
(* and the message is never given twice. A board note and its files are  *)
(* one commit (BoardPost), never a note without its files.                *)
(* Row 3.8 (BUS-9): a send whose store commit fails for good             *)
(* (SendRefused) or with an uncertain outcome (SendUncertain, durable yet  *)
(* not told Ok) stops the engine (fail stop, as v1): nothing happens until *)
(* the restart (Crash). The sender is never told "refused" for a message   *)
(* the store holds, so it does not send it again.                          *)
(* Row 3.8 (BUS-1 restart half): the driver's record carries the bus       *)
(* attempt it is about to send, in the same store transaction as the turn  *)
(* (driverHas, durable), before the line is written. A restart loses a     *)
(* kept answer, or falls between that commit and the write (GiveCutSet);   *)
(* the probe then answers from that record: an attempt it does not name    *)
(* was never taken (ReconcileNegative), one it names may have been         *)
(* (MarkUnknown: the AI is told of it, said to be so). Never by            *)
(* liveness, and never told delivered on the record alone.                 *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS AIs, Sessions, Owner, Keys, BoardNotes, MaxMsgs, MaxCrashes, MaxAsides, Mode, Tabs, FinishFaults

Modes == {"ok", "silentlylost", "doubletake", "midturnavailable", "deliverwhileoff", "secretmessage", "stackscheduled", "closerestores", "migratedrop", "skipnotice",
          "finishforget", "postbeforefiles", "uncertainasrefused", "probebyliveness", "evidenceisproof",
          "dispatchbehind", "revivebehind"}
DefaultOwner == [s \in Sessions |-> IF s = 1 THEN "a" ELSE "b"]
ASSUME Mode \in Modes
ASSUME \A s \in Sessions : Owner[s] \in AIs
ASSUME MaxMsgs \in Nat /\ MaxCrashes \in Nat /\ MaxAsides \in Nat
\* FinishFaults: a delivery's finish commit may be refused (row 3.8). AppBusFinish.cfg checks it with one tab, which
\* no finish step touches, so the check keeps inside its time cap; AppBus.cfg checks everything else with two tabs.
ASSUME FinishFaults \in BOOLEAN
\* Tabs: further sessions, without mail, that are opened and closed (archived); disjoint from Sessions.
ASSUME Tabs \cap Sessions = {}

Duties == {"on", "available", "off"}
MsgStates == {"unused", "queued", "held", "pending", "delivered", "wake_failed", "unknown", "lost", "set_aside"}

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
    \* Set aside (row 3.5): a message record this build cannot read (damaged, or written by a newer build) is
    \* moved, bytes untouched, into bus.quarantine by a commit, and the person is told (BusEngine::settle_set_aside,
    \* the durable owed marks in bus.aside_owed, which Crash keeps; the engine's announce_bus_set_aside).
    asideFrom,              \* [1..MaxMsgs -> MsgStates]: the stage its stored record holds while set aside
    asideOwed,              \* SUBSET 1..MaxMsgs: moved by a commit, the person not yet told
    asideNotice,            \* SUBSET 1..MaxMsgs: set aside, and the person told
    unrecorded,             \* SUBSET 1..MaxMsgs: taken, answered by the driver, finish not committed
                            \* (BusEngine::unrecorded_finishes_, memory only)
    noteFiles,              \* [BoardNotes -> BOOLEAN]: the note's files are stored under its id
    driverHas,              \* SUBSET 1..MaxMsgs: the driver's durable record holds m's current attempt
                            \* (drivers::kBusGivenKind, written in the transaction of the record that holds it)
    sendLog,                \* ghost sequence of [told, slot] for each failed send: what its sender was told, and
                            \* the message slot it landed in (0: nothing landed)
    stopped,                \* BOOLEAN: the engine failed stop on a failed commit; only a restart (Crash) follows
    msgBatch                \* history [1..MaxMsgs -> SUBSET 1..MaxMsgs]: the batch a pending message was taken in, else {}

vars == <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns,
          schedCount, boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff,
          archived, closed, legacyBlob, lostOnMigrate, asideFrom, asideOwed, asideNotice, unrecorded, noteFiles,
          driverHas, sendLog, stopped, msgBatch>>
asideVars == <<asideFrom, asideOwed, asideNotice>>
\* sendLog rides in both groups: only the failed sends, MigrateLegacy and Crash name it apart. stopped is Next's.
tabVars == <<archived, closed, legacyBlob, lostOnMigrate, sendLog>>
migVars == <<legacyBlob, lostOnMigrate, sendLog>>
afterVars == <<unrecorded, noteFiles, driverHas>>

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
    /\ asideFrom \in [1..MaxMsgs -> MsgStates]
    /\ asideOwed \subseteq 1..MaxMsgs
    /\ asideNotice \subseteq 1..MaxMsgs
    /\ unrecorded \subseteq 1..MaxMsgs
    /\ noteFiles \in [BoardNotes -> BOOLEAN]
    /\ driverHas \subseteq 1..MaxMsgs
    /\ \A i \in 1..Len(sendLog) : sendLog[i].told \in {"refused", "uncertain"} /\ sendLog[i].slot \in 0..MaxMsgs
    /\ stopped \in BOOLEAN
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
    /\ asideFrom = [m \in 1..MaxMsgs |-> "unused"]
    /\ asideOwed = {}
    /\ asideNotice = {}
    /\ unrecorded = {}
    /\ noteFiles = [n \in BoardNotes |-> FALSE]
    /\ driverHas = {}
    /\ sendLog = <<>>
    /\ stopped = FALSE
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
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgTurns, schedCount, boardOpen, boardChecked, boardTakers,
                 midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

SendSecret(s) ==
    /\ Mode = "secretmessage"
    /\ msgCount < MaxMsgs
    /\ LET m == msgCount + 1
       IN /\ msgCount' = m
          /\ msgTo' = [msgTo EXCEPT ![m] = s]
          /\ msgState' = [msgState EXCEPT ![m] = "queued"]
          /\ msgClean' = [msgClean EXCEPT ![m] = FALSE]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgTurns, schedCount, boardOpen, boardChecked, boardTakers,
                 midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* A send's commit failed for good (store Failed: the log was cut back, nothing landed): the sender is told refused
\* (store_failed) and the engine fails stop. Bounded by MaxMsgs failed sends, and only while a restart is left.
SendRefused(s) ==
    /\ Len(sendLog) < MaxMsgs
    /\ crashes < MaxCrashes
    /\ sendLog' = Append(sendLog, [told |-> "refused", slot |-> 0])
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate>>
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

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
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgTurns, schedCount, boardOpen, boardChecked, boardTakers,
                 midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* The messages of session s taken in a batch whose turn is not yet confirmed (TakenPending).
Unconfirmed(s) == {m \in 1..msgCount : msgTo[m] = s /\ msgState[m] = "pending"}

\* The take commit (dispatch_session's first mutate). The code's take guard: nothing new is taken for a session
\* while a batch of it is taken and not finished ("Keep each session's next batch behind its unconfirmed batch").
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
    \* A new take is a new attempt: the driver's record names an earlier attempt, never this one.
    /\ driverHas' = driverHas \ M
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<unrecorded, noteFiles>>
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, asideVars>>

\* msgTurns counts every time a driver is given the message (capped at 2 to stay finite): a duplicate turn of one
\* message is a give after an earlier one, and OneTurnPerMessage refuses it.
Given(M) == [m \in 1..MaxMsgs |-> IF m \in M /\ msgTurns[m] < 2 THEN msgTurns[m] + 1 ELSE msgTurns[m]]

\* The probe's two answers come from the driver's record, not from whether the driver lives (row 3.8, BUS-1
\* restart half). Mode "finishforget" (the code before row 3.8) and "probebyliveness" (the kept answer, but the
\* engine's probe of before: a driver that is down never had it) answer negative for a message the driver has.
ProbeByLiveness == Mode \in {"finishforget", "probebyliveness"}

\* The driver takes the turn and the finish commit records it (or confirm_vendor_turn does, for a turn dispatched
\* pending confirmation). A take is given once (dispatch_session's one sink_.deliver): its give writes the attempt
\* into the driver's record in the transaction of the record that holds the prompt (driverHas).
DeliverSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ M \cap unrecorded = {}
    /\ M \cap driverHas = {}
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "delivered" ELSE msgState[m]]
    /\ msgTurns' = Given(M)
    /\ driverHas' = driverHas \cup M
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<unrecorded, noteFiles>>
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* The driver takes the turn and the finish commit is refused: the store still says "pending". The bus keeps the
\* driver's answer in memory (unrecorded). Mode "finishforget" is the reversed witness, the code before row 3.8: the
\* answer is forgotten, so a probe may requeue a message the driver already has and it is given twice.
FinishFailsSet(M) ==
    /\ FinishFaults
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ M \cap unrecorded = {}
    /\ M \cap driverHas = {}
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgTurns' = Given(M)
    /\ driverHas' = driverHas \cup M
    /\ unrecorded' = IF Mode = "finishforget" THEN unrecorded ELSE unrecorded \cup M
    /\ UNCHANGED noteFiles
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* The kept answer is committed (record_unrecorded_finish_locked, before the tab's next take, driver exit or
\* restart recovery): delivered, and the driver is not given it again.
RecordFinishSet(M) ==
    /\ M # {}
    /\ M \subseteq unrecorded
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "delivered" ELSE msgState[m]]
    /\ unrecorded' = unrecorded \ M
    /\ UNCHANGED <<noteFiles, driverHas>>
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* The driver could not start (FailedStart): it never took this attempt.
WakeFailSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ M \cap unrecorded = {}
    /\ M \cap driverHas = {}
    /\ \A m \in M : msgState[m] \in {"queued", "pending"}
    /\ LET nxt == IF Mode = "silentlylost" THEN "lost" ELSE "wake_failed"
       IN msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN nxt ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* A probe never decides an attempt whose answer the bus keeps (reconcile_state_locked skips it). Negative: the
\* driver's record does not hold this attempt (EngineBusWakeSink::probe_attempt, ConfirmedNotAccepted).
ReconcileNegSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ M \cap unrecorded = {}
    /\ (ProbeByLiveness \/ M \cap driverHas = {})
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "queued" ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* The driver's record names the attempt and its line was never written: the commit of the record landed with an
\* uncertain outcome (the engine fails stop, nothing is sent), or the process died between that commit and the write.
\* Only the restart follows. Bounded by the restarts left.
GiveCutSet(M) ==
    /\ FinishFaults
    /\ crashes < MaxCrashes
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ M \cap unrecorded = {}
    /\ M \cap driverHas = {}
    /\ \A m \in M : msgState[m] = "pending"
    /\ driverHas' = driverHas \cup M
    /\ UNCHANGED <<unrecorded, noteFiles>>
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* Mode "evidenceisproof" is the reversed witness: the record's naming the attempt taken as proof that the driver had
\* it, so a message whose line was never written is told delivered and never reaches the AI.
ReconcilePosSet(M) ==
    /\ Mode = "evidenceisproof"
    /\ M # {}
    /\ M \subseteq driverHas
    /\ M \cap unrecorded = {}
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "delivered" ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* The driver's record names the attempt (EngineBusWakeSink::probe_attempt, MayHaveAccepted), or the tab has no
\* authoritative probe: the message may have been read. The AI is told of it, said to be so (not modelled here).
MarkUnknownSet(M) ==
    /\ M # {}
    /\ M \subseteq 1..msgCount
    /\ M \cap unrecorded = {}
    /\ \A m \in M : msgState[m] = "pending"
    /\ msgState' = [m \in 1..MaxMsgs |-> IF m \in M THEN "unknown" ELSE msgState[m]]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

Dispatch(m) == DispatchSet(msgTo[m], {m})
DeliverPending(m) == DeliverSet({m})
FinishFails(m) == FinishFailsSet({m})
RecordFinish(m) == RecordFinishSet({m})
WakeFail(m) == WakeFailSet({m})
ReconcileNegative(m) == ReconcileNegSet({m})
ReconcilePositive(m) == ReconcilePosSet({m})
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
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

HumanPrompt(s) ==
    /\ ~turn[s]
    /\ turn' = [turn EXCEPT ![s] = TRUE]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

EndTurn(s) ==
    /\ turn[s]
    /\ turn' = [turn EXCEPT ![s] = FALSE]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

Schedule(a, k) ==
    /\ IF schedCount[a, k] = 0
       THEN schedCount' = [schedCount EXCEPT ![a, k] = 1]
       ELSE IF Mode = "stackscheduled" /\ schedCount[a, k] < 2
            THEN schedCount' = [schedCount EXCEPT ![a, k] = schedCount[a, k] + 1]
            ELSE schedCount' = schedCount
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

CancelScheduled(a, k) ==
    /\ schedCount[a, k] > 0
    /\ schedCount' = [schedCount EXCEPT ![a, k] = 0]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* BusBoardHost::post: the note's files are whole on disk before its one commit names them, so that commit puts both on
\* the board and a refused one neither (the files' own steps: engine/models/BoardFiles.tla).
\* Mode "postbeforefiles" is the reversed witness, the code before row 3.8: the note commits first and its files
\* are moved under its id by a later commit (MoveFiles), which may be refused and leave the note without them.
BoardPost(n) ==
    /\ ~boardOpen[n]
    /\ boardTakers[n] = {}
    /\ boardOpen' = [boardOpen EXCEPT ![n] = TRUE]
    /\ boardChecked' = [boardChecked EXCEPT ![n] = {}]
    /\ noteFiles' = IF Mode = "postbeforefiles" THEN noteFiles ELSE [noteFiles EXCEPT ![n] = TRUE]
    /\ UNCHANGED <<unrecorded, driverHas>>
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

MoveFiles(n) ==
    /\ Mode = "postbeforefiles"
    /\ boardOpen[n]
    /\ ~noteFiles[n]
    /\ noteFiles' = [noteFiles EXCEPT ![n] = TRUE]
    /\ UNCHANGED <<unrecorded, driverHas>>
    /\ UNCHANGED tabVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

BoardCheck(a, n) ==
    /\ Mode = "doubletake"
    /\ boardOpen[n]
    /\ a \notin boardChecked[n]
    /\ boardChecked' = [boardChecked EXCEPT ![n] = boardChecked[n] \cup {a}]
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardOpen, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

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
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                 boardChecked, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* A restart loses the kept answers (memory, unrecorded); the driver's record (driverHas) is durable. Each message
\* still taken is then decided by the probe from that record (row 3.8, BUS-1 restart half), so a crash with a kept
\* answer is allowed: the fail stop after a sticky refused finish ends in one.
Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ turn' = [s \in Sessions |-> FALSE]
    /\ IF Mode = "silentlylost"
       THEN msgState' = [m \in 1..MaxMsgs |-> IF msgState[m] \in {"queued", "held"} THEN "lost" ELSE msgState[m]]
       ELSE msgState' = msgState
    /\ unrecorded' = {}
    \* RefusedMeansAbsent is judged when the sender is told, which is before the restart; a refused send's slot is
    \* 0 for good, so forgetting the log here loses nothing and keeps the space after a restart one.
    /\ sendLog' = <<>>
    /\ UNCHANGED <<archived, closed, legacyBlob, lostOnMigrate>>
    /\ UNCHANGED <<noteFiles, driverHas>>
    /\ UNCHANGED <<duty, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* BusEngine::archive_session, what closing a tab does: the closed session is archived (a repeat close is a
\* no-op) and no other session's archived flag moves. Mode "closerestores" is v1's shape, reversed: the close
\* also brings back the AI's other archived sessions.
CloseTab(t) ==
    /\ archived' = [u \in Tabs |-> IF u = t THEN TRUE
                                    ELSE IF Mode = "closerestores" THEN FALSE ELSE archived[u]]
    /\ closed' = closed \cup {t}
    /\ UNCHANGED migVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

\* The one way back: an explicit, named restore. BusEngine has none (load_session was removed); a restore
\* added later must be its own call, never reached from a close.
Restore(t) ==
    /\ archived[t]
    /\ archived' = [archived EXCEPT ![t] = FALSE]
    /\ closed' = closed \ {t}
    /\ UNCHANGED migVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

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
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount, boardOpen,
                 boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff, asideVars>>

Stutter == UNCHANGED vars

\* A sent message's record becomes unreadable to this build (disk damage, or a newer build wrote it): the load
\* sets it aside and the commit after it moves it into bus.quarantine, bytes untouched. It leaves delivery from
\* whatever stage it was in and keeps that stage in its bytes; the move is owed a notice to the person. Bounded
\* by MaxAsides, as Crash is by MaxCrashes: at most that many messages set aside at once (a bound with no history,
\* so a set-aside and its revival bring the state back rather than doubling the state space).
SetAside(m) ==
    /\ Cardinality({k \in 1..MaxMsgs : msgState[k] = "set_aside"}) < MaxAsides
    /\ ~legacyBlob
    /\ m <= msgCount
    /\ msgState[m] \notin {"unused", "lost", "set_aside"}
    /\ msgState' = [msgState EXCEPT ![m] = "set_aside"]
    /\ asideFrom' = [asideFrom EXCEPT ![m] = msgState[m]]
    /\ asideOwed' = asideOwed \cup {m}
    /\ UNCHANGED asideNotice
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount,
                   boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* The engine tells the person, once, of every move owed a notice (announce_bus_set_aside). Mode "skipnotice" is
\* its reversed witness: the moves are taken and no one is told.
NoticeAside ==
    /\ asideOwed # {}
    /\ asideNotice' = IF Mode = "skipnotice" THEN asideNotice ELSE asideNotice \cup asideOwed
    /\ asideOwed' = {}
    /\ UNCHANGED asideFrom
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgState, msgClean, msgTurns, schedCount,
                   boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

\* A build that can read the record restores it at load (decode_keyed_snapshot) and the next commit drops its
\* quarantine copy: it comes back in the stage its stored record holds, the stage it had when it was set aside.
\* One set aside while pending comes back pending, its attempt unconfirmed: it waits in bus.quarantine while its
\* session holds any unconfirmed batch (decode_keyed_snapshot), as DispatchSet waits, so the session never holds two
\* (OneUnconfirmedBatch). Mode "revivebehind" is its reversed witness: a rollback build sets aside a taken batch and
\* dispatches new mail, and the newer build then revives the old batch beside the new one.
Revive(m) ==
    /\ msgState[m] = "set_aside"
    /\ (asideFrom[m] # "pending" \/ Unconfirmed(msgTo[m]) = {} \/ Mode = "revivebehind")
    /\ msgState' = [msgState EXCEPT ![m] = asideFrom[m]]
    /\ asideFrom' = [asideFrom EXCEPT ![m] = "unused"]
    /\ asideOwed' = asideOwed \ {m}
    /\ asideNotice' = asideNotice \ {m}
    /\ UNCHANGED tabVars
    /\ UNCHANGED afterVars
    /\ UNCHANGED <<duty, turn, crashes, msgCount, msgTo, msgClean, msgTurns, schedCount,
                   boardOpen, boardChecked, boardTakers, midTurnDeliveredAvail, deliveredWhileOff>>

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

Live ==
    \/ \E s \in Sessions : SendClean(s) \/ SendSecret(s) \/ HumanPrompt(s) \/ EndTurn(s)
    \/ \E m \in 1..MaxMsgs : Dispatch(m) \/ DeliverPending(m) \/ WakeFail(m) \/ ReconcileNegative(m) \/ MarkUnknown(m)
                              \/ FinishFails(m) \/ RecordFinish(m) \/ ReconcilePositive(m)
    \/ \E m \in 1..MaxMsgs : SetAside(m) \/ Revive(m)
    \/ NoticeAside
    \/ \E s \in Sessions, M \in SUBSET (1..MaxMsgs) : DispatchSet(s, M)
    \/ \E a \in AIs, d \in Duties : SetDuty(a, d)
    \/ \E a \in AIs, k \in Keys : Schedule(a, k) \/ CancelScheduled(a, k)
    \/ \E n \in BoardNotes : BoardPost(n) \/ MoveFiles(n) \/ \E a \in AIs : BoardCheck(a, n) \/ BoardTake(a, n)
    \/ \E t \in Tabs : CloseTab(t) \/ Restore(t)
    \/ MigrateLegacy

\* Fail stop (row 3.8): a failed send's commit stops the engine; nothing else happens until the restart.
FailedSend == \E s \in Sessions : SendRefused(s) \/ SendUncertain(s)
\* So does the driver's own commit, or the process dying, before a taken message's line is written.
GiveCut == \E m \in 1..MaxMsgs : GiveCutSet({m})

Next ==
    \/ ~stopped /\ Live /\ UNCHANGED stopped
    \/ ~stopped /\ (FailedSend \/ GiveCut) /\ stopped' = TRUE
    \/ Crash /\ stopped' = FALSE
    \/ Stutter

Spec == Init /\ [][Next /\ BatchStep]_vars

NeverSilentlyLost == \A m \in 1..MaxMsgs : (m <= msgCount) => msgState[m] # "lost"
\* A set-aside message is never lost: it is a sent message, and the stage its kept record holds is one Revive can
\* bring it back to.
SetAsideKept == \A m \in 1..MaxMsgs : msgState[m] = "set_aside" =>
    /\ m <= msgCount
    /\ asideFrom[m] \notin {"unused", "lost", "set_aside"}
\* And always noticed: the person has been told of it, or the notice is still owed (never dropped untold).
SetAsideNoticed == \A m \in 1..MaxMsgs : msgState[m] = "set_aside" => m \in asideOwed \cup asideNotice
OneTaker == \A n \in BoardNotes : Cardinality(boardTakers[n]) <= 1
AvailableNoMidTurn == ~midTurnDeliveredAvail
NoneWhileOff == ~deliveredWhileOff
NoUnredactedSecret == \A m \in 1..MaxMsgs : (m <= msgCount) => msgClean[m] = TRUE
NoStackedScheduled == \A a \in AIs, k \in Keys : schedCount[a, k] <= 1
OneTurnPerMessage == \A m \in 1..MaxMsgs : msgTurns[m] <= 1
\* A message told delivered was given to a driver.
DeliveredWasGiven == \A m \in 1..MaxMsgs : msgState[m] = "delivered" => msgTurns[m] >= 1
\* A session archived stays archived unless an explicit Restore: no close brings one back.
ArchivedStaysArchived == \A t \in closed : archived[t]
NoMessageLostOnMigrate == ~lostOnMigrate
\* Row 3.8: an open note on the board has its files.
OpenNoteHasFiles == \A n \in BoardNotes : boardOpen[n] => noteFiles[n]
\* A sender told its send was refused has no message in the store: a resend cannot make it twice.
RefusedMeansAbsent ==
    \A i \in 1..Len(sendLog) :
        sendLog[i].told = "refused" => (sendLog[i].slot = 0 \/ msgState[sendLog[i].slot] = "unused")
\* At most one unconfirmed batch per session: every message of a session awaiting confirmation was taken together.
OneUnconfirmedBatch == \A s \in Sessions : \A m, k \in Unconfirmed(s) : msgBatch[m] = msgBatch[k]

=============================================================================
