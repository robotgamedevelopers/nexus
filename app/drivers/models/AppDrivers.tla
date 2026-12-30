----------------------------- MODULE AppDrivers -----------------------------
(* Engine Layer A8 formal specification: native C++ multi-harness drivers,
   single-turn coordination, background child tracking, quota/resetAt auto-wake,
   adminStart 0% refusal vs fallback credits, PQ hybrid CLI verification + canary,
   durable cut-turn RETURNED notices, and FIFO steer serialization.
   Every variable and invariant is strictly over real production fields on
   SessionSnapshot / HarnessUpdater (zero shadow fields, zero fault flags),
   but for the history variables (queuedTotal, fromQueue, steerKeptHist,
   nextId, openedId, noticed and each queued prompt's id and grown),
   which say what happened so the invariants on a failed open can be stated.

   A turn that fails to open (its write fails, or its driver is down:
   OpenFails) changes nothing: the queued prompt it was for stays queued,
   and the previous turn's steer records stay. A prompt whose line could
   never be sent is refused when it is submitted; one that grows over the
   cap after (a RETURNED notice owed since: HeadGrows) leaves the queue at
   its open with a notice the person sees, never retried (OpenTooLarge). A
   prompt submitted while prompts wait goes behind them (OldestFirst). A
   steer whose line never reached the driver leaves no record the adapter
   awaits an ack for (PR #1280 review).

   Row 3.8 (after-commit), as v1 (src/server/server.cpp:3180, pass.h): an action that changes the session's
   record commits it first (Commit), and only then does its line reach the driver, a sibling get woken or the
   window and the bus see it. A commit the store fails is a fail-stop (FailStop): the store refuses every
   later commit, so the engine stops, sending, waking and telling nothing of it, and starts again from the
   store; no action follows it here. A crash is the one action applied whatever its commit does (the driver is gone):
   its failed commit is a fail-stop too (CrashOrCutDriver). CreditReset is the engine's tick that lifts a hold whose
   reset time has passed. storedOpen, storedSeq and storedOut are the store's copy of the record; sentSeq and
   steerAfterCommit are history. *)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS
    Sessions,     \* session identifiers
    MaxTurns,     \* max turns opened per trace
    MaxTime,      \* discrete clock horizon
    MaxCrashes,   \* max sudden restarts
    Fault,        \* "none" or one of 11 reversed witness bugs
    OpenFailures, \* BOOLEAN: take TakeQueued, OpenFails, SteerWrite and SteerSettled (their own configuration,
                  \* AppDriversOpenFailures.cfg, at smaller turn, clock and crash bounds, keeps each check under its cap)
    CommitFailures \* BOOLEAN: take FailStop and ReleaseAccount (AppDriversCommitFailures.cfg and its witnesses)

ASSUME Fault \in {"none", "overlappingturns", "wakewhilethrottled", "adminstartzero",
                  "unverifiedcli", "concurrentsteer", "losequeued", "openwipessteers", "phantomsteer",
                  "noencodedcheck", "retrytoolarge", "submitskips", "queuewake", "wakeonstopped",
                  "wakesignedout", "peersteerwhileheld", "stopkeepsdriver",
                  "sendafterfail", "steerafterfail", "wakeafterfail", "tellafterfail"}
ASSUME MaxTurns >= 1 /\ MaxTime >= 1
ASSUME OpenFailures \in BOOLEAN /\ CommitFailures \in BOOLEAN

VARIABLES
    clock,              \* monotonic server clock (0..MaxTime)
    turnsTotal,         \* total turns opened
    crashes,            \* total crashes / restarts
    driverAlive,        \* [s -> BOOLEAN]: live driver process (SessionSnapshot::driver_alive)
    durableLive,        \* [s -> BOOLEAN]: A2 durable driver-started mark (SessionSnapshot::durable_live)
    openTurns,          \* [s -> 0..2]: active open turn (SessionSnapshot::open_turn != 0)
    turnSeq,            \* [s -> Nat]: last turn seq assigned
    queueLen,           \* [s -> Nat]: queued prompts, a request that a limit refused included (SessionSnapshot::queue.size())
    children,           \* [s -> 0..2]: background child agents (SessionSnapshot::child_count)
    stoppedChildren,    \* [s -> BOOLEAN]: cancellation survives the session stop until the child group ends
    creditsOut,         \* [s -> BOOLEAN]: out of credits (SessionCredits::exhausted)
    quotaZero,          \* [s -> BOOLEAN]: included quota window hit 0% left (!zero_quota_window(snap).empty() from SessionSnapshot::meter)
    hasFallback,        \* [s -> BOOLEAN]: fallback credits available (SessionCredits::fallback_available)
    resetAt,            \* [s -> 0..MaxTime]: reset time (0: none)
    wakePending,        \* [s -> BOOLEAN]: automated resetAt wake or bus wake owed (SessionSnapshot::wake_pending)
    driverDown,         \* [s -> BOOLEAN]: driver marked down needing recovery/adminStart (SessionSnapshot::driver_down)
    signInHeld,         \* [s -> BOOLEAN]: held for missing login (SessionSnapshot::sign_in_held)
    returnOwed,         \* [s -> Nat]: unconfirmed cut-turn RETURNED notices (SessionSnapshot::return_owed)
    returnCarried,      \* [s -> BOOLEAN]: RETURNED notice sent in current unconfirmed turn (SessionSnapshot::return_carried)
    cliActive,          \* 1..2: installed vendor CLI slot (HarnessUpdater::active_version)
    cliPrev,            \* 1..2: previous kept vendor CLI slot
    cliVerified,        \* [1..2 -> BOOLEAN]: hybrid ML-DSA-65 + Ed25519 + SHA-256 verified
    cliCanaryOk,        \* [1..2 -> BOOLEAN]: --check canary passed
    cliUpdating,        \* BOOLEAN: canary in progress (prev slot kept until canary passes)
    mcpWait,            \* [s -> BOOLEAN]: turn blocked inside MCP tool call (SessionSnapshot::mcp_wait_active)
    inFlightSteers,     \* [s -> 0..2]: in-flight steers on open turn (SessionSnapshot::in_flight_steers.size())
    openWake,           \* [s -> BOOLEAN]: the turn last opened is a wake (SessionSnapshot::open_turn_is_wake; read while open)
    queuedTotal,        \* [s -> Nat]: history: prompts ever queued
    fromQueue,          \* [s -> Nat]: history: queued prompts a turn opened with
    steerKept,          \* [s -> BOOLEAN]: the last turn's steer records (SessionSnapshot::delivered_steers / refused_steers non-empty)
    steerKeptHist,      \* [s -> BOOLEAN]: history: a steer was recorded since a turn last opened
    ackAwait,           \* [s -> BOOLEAN]: the adapter awaits an ack for an untaken steer (HarnessAdapter::claude_steers_)
    steerLive,          \* [s -> BOOLEAN]: a steer line reached the driver this turn, not yet taken (Claude's in_flight_steers)
    q,                  \* [s -> Seq]: the queue (SessionSnapshot::queue), each prompt [id, big, grown]: big, its line as its
                        \* open would write it is over the cap; grown (history), it became big after it was queued
    nextId,             \* [s -> Nat]: history: the id the next prompt submitted gets
    openedId,           \* [s -> Nat]: history: the id of the prompt the last turn opened with (0: none yet)
    tooLargeKept,       \* [s -> BOOLEAN]: the queue holds a prompt its open refused for size
    noticed,            \* [s -> Nat]: history: queued prompts taken out with a notice, never sent
    stopped,            \* [s -> BOOLEAN]: the person's stop (SessionSnapshot::stopped_by_person): only the person opens
    wakesQueued,        \* [s -> Nat]: driver wakes waiting in the queue (SessionSnapshot::queue entries with is_wake)
    peerSteered,        \* [s -> BOOLEAN]: history: another AI's message was steered into the open turn since it opened
                        \* (steer_open_turn with person false answered ok)
    storeOk,            \* BOOLEAN: the store takes commits (!Store::failed()); FALSE from a failed commit on (FailStop)
    storedOpen,         \* [s -> 0..2]: the store's record: open_turn != 0
    storedSeq,          \* [s -> 0..MaxTurns]: the store's record: next_turn - 1, the turns opened
    storedOut,          \* [s -> BOOLEAN]: the store's record: credits_out
    sentSeq,            \* [s -> 0..MaxTurns]: history: the last turn whose line reached the driver
    steerAfterCommit    \* [s -> BOOLEAN]: history: the session's record was committed just before the last steer line
                        \* was written (the steer itself is not in the record: pending steers are not serialized)

vars == <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
          children, stoppedChildren, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
          signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified, cliCanaryOk,
          cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept, steerKeptHist,
          ackAwait, steerLive, q, nextId, openedId, tooLargeKept, noticed,
          storeOk, storedOpen, storedSeq, storedOut, sentSeq, steerAfterCommit,
          stopped, wakesQueued, openWake, peerSteered>>

\* The stop and the driver's wake (row 2.7): only PersonStop, DriverWake and the person's open change them, so every
\* action that leaves the queue's or the steers' records alone leaves them alone too.
wakeVars == <<stopped, wakesQueued>>
qVars == <<q, nextId, openedId, tooLargeKept, noticed, wakeVars>>
steerVars == <<queuedTotal, fromQueue, steerKept, steerKeptHist, ackAwait, steerLive, q, nextId, openedId,
               tooLargeKept, noticed, wakeVars, peerSteered>>
storeVars == <<storeOk, storedOpen, storedSeq, storedOut, sentSeq, steerAfterCommit>>

ZeroMap == [s \in Sessions |-> 0]
FalseMap == [s \in Sessions |-> FALSE]

TypeOK ==
    /\ clock \in 0..MaxTime
    /\ turnsTotal \in 0..MaxTurns
    /\ crashes \in 0..MaxCrashes
    /\ driverAlive \in [Sessions -> BOOLEAN]
    /\ durableLive \in [Sessions -> BOOLEAN]
    /\ openTurns \in [Sessions -> 0..2]
    /\ turnSeq \in [Sessions -> 0..MaxTurns]
    /\ queueLen \in [Sessions -> 0..2 * MaxTurns]
    /\ children \in [Sessions -> 0..2]
    /\ stoppedChildren \in [Sessions -> BOOLEAN]
    /\ \A s \in Sessions : stoppedChildren[s] => children[s] > 0
    /\ creditsOut \in [Sessions -> BOOLEAN]
    /\ quotaZero \in [Sessions -> BOOLEAN]
    /\ hasFallback \in [Sessions -> BOOLEAN]
    /\ resetAt \in [Sessions -> 0..MaxTime]
    /\ wakePending \in [Sessions -> BOOLEAN]
    /\ driverDown \in [Sessions -> BOOLEAN]
    /\ signInHeld \in [Sessions -> BOOLEAN]
    /\ returnOwed \in [Sessions -> 0..(MaxTurns + MaxCrashes + 2)]
    /\ returnCarried \in [Sessions -> BOOLEAN]
    /\ cliActive \in {1, 2}
    /\ cliPrev \in {1, 2}
    /\ cliVerified \in [1..2 -> BOOLEAN]
    /\ cliCanaryOk \in [1..2 -> BOOLEAN]
    /\ cliUpdating \in BOOLEAN
    /\ mcpWait \in [Sessions -> BOOLEAN]
    /\ inFlightSteers \in [Sessions -> 0..2]
    /\ openWake \in [Sessions -> BOOLEAN]
    /\ queuedTotal \in [Sessions -> Nat]
    /\ fromQueue \in [Sessions -> Nat]
    /\ steerKept \in [Sessions -> BOOLEAN]
    /\ steerKeptHist \in [Sessions -> BOOLEAN]
    /\ ackAwait \in [Sessions -> BOOLEAN]
    /\ steerLive \in [Sessions -> BOOLEAN]
    /\ \A s \in Sessions: \A i \in 1..Len(q[s]):
           q[s][i].id \in Nat /\ q[s][i].big \in BOOLEAN /\ q[s][i].grown \in BOOLEAN
    /\ nextId \in [Sessions -> Nat]
    /\ openedId \in [Sessions -> Nat]
    /\ tooLargeKept \in [Sessions -> BOOLEAN]
    /\ noticed \in [Sessions -> Nat]
    /\ stopped \in [Sessions -> BOOLEAN]
    /\ wakesQueued \in [Sessions -> Nat]
    /\ peerSteered \in [Sessions -> BOOLEAN]
    /\ storeOk \in BOOLEAN
    /\ storedOpen \in [Sessions -> 0..2]
    /\ storedSeq \in [Sessions -> 0..MaxTurns]
    /\ storedOut \in [Sessions -> BOOLEAN]
    /\ sentSeq \in [Sessions -> 0..MaxTurns]
    /\ steerAfterCommit \in [Sessions -> BOOLEAN]

Init ==
    /\ clock = 0
    /\ turnsTotal = 0
    /\ crashes = 0
    /\ driverAlive = FalseMap
    /\ durableLive = FalseMap
    /\ openTurns = ZeroMap
    /\ turnSeq = ZeroMap
    /\ queueLen = ZeroMap
    /\ children = ZeroMap
    /\ stoppedChildren = FalseMap
    /\ creditsOut = FalseMap
    /\ quotaZero = FalseMap
    /\ hasFallback = FalseMap
    /\ resetAt = ZeroMap
    /\ wakePending = FalseMap
    /\ driverDown = FalseMap
    /\ signInHeld = FalseMap
    /\ returnOwed = ZeroMap
    /\ returnCarried = FalseMap
    /\ cliActive = 1
    /\ cliPrev = 1
    /\ cliVerified = [v \in 1..2 |-> v = 1]
    /\ cliCanaryOk = [v \in 1..2 |-> v = 1]
    /\ cliUpdating = FALSE
    /\ mcpWait = FalseMap
    /\ inFlightSteers = ZeroMap
    /\ openWake = FalseMap
    /\ queuedTotal = ZeroMap
    /\ fromQueue = ZeroMap
    /\ steerKept = FalseMap
    /\ steerKeptHist = FalseMap
    /\ ackAwait = FalseMap
    /\ steerLive = FalseMap
    /\ q = [s \in Sessions |-> <<>>]
    /\ nextId = [s \in Sessions |-> 1]
    /\ openedId = ZeroMap
    /\ tooLargeKept = FalseMap
    /\ noticed = ZeroMap
    /\ stopped = FalseMap
    /\ wakesQueued = ZeroMap
    /\ peerSteered = FalseMap
    /\ storeOk = TRUE
    /\ storedOpen = ZeroMap
    /\ storedSeq = ZeroMap
    /\ storedOut = FalseMap
    /\ sentSeq = ZeroMap
    /\ steerAfterCommit = FalseMap

\* Held (v1.0.80 src/server/credits.h:86-112): out of credits with a reset time ahead. Nothing but the person's own
\* prompt goes to the account then; with no reset time (resetAt = 0) nothing is held. Fallback credits play no part:
\* v1 reads them only for the admin start's 0% check (src/sync/hub.cpp:5490-5506).
IsHeld(s) == creditsOut[s] /\ resetAt[s] > clock
\* A request that a limit refused waits first (SessionSnapshot::Limit, limit_moves.cpp; AppLimitMoves.tla has its whole
\* story): nothing opens by itself, and a wake is kept.
AtLimit(s) == creditsOut[s] /\ openTurns[s] = 0 /\ queueLen[s] > 0
QuietAll == \A s \in Sessions: openTurns[s] = 0

\* The session's record as the action leaves it is committed (persist_session) before anything of it is sent or
\* told. Next takes every action but FailStop only while storeOk.
Commit(s) ==
    /\ storedOpen' = [storedOpen EXCEPT ![s] = openTurns'[s]]
    /\ storedSeq' = [storedSeq EXCEPT ![s] = turnSeq'[s]]
    /\ storedOut' = [storedOut EXCEPT ![s] = creditsOut'[s]]
    /\ UNCHANGED storeOk
NoCommit == UNCHANGED <<storeOk, storedOpen, storedSeq, storedOut>>
\* A turn's line reaches the driver after its open is committed (open_turn_internal, row 3.8 DRV-1).
SendTurn(s) == sentSeq' = [sentSeq EXCEPT ![s] = turnSeq'[s]]

\* A turn that opens starts with no steer records and nothing awaited.
OpenClearsSteers(s) ==
    /\ steerKept' = [steerKept EXCEPT ![s] = FALSE]
    /\ steerKeptHist' = [steerKeptHist EXCEPT ![s] = FALSE]
    /\ ackAwait' = [ackAwait EXCEPT ![s] = FALSE]
    /\ steerLive' = [steerLive EXCEPT ![s] = FALSE]
    /\ peerSteered' = [peerSteered EXCEPT ![s] = FALSE]

\* Done (or a quota cut) ends the turn: nothing is awaited; the records stay until a turn opens.
TurnEndsSteers(s) ==
    /\ ackAwait' = [ackAwait EXCEPT ![s] = FALSE]
    /\ steerLive' = [steerLive EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<queuedTotal, fromQueue, steerKept, steerKeptHist, peerSteered>>
    /\ UNCHANGED qVars

Tick ==
    /\ clock < MaxTime
    /\ clock' = clock + 1
    /\ UNCHANGED <<openWake, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

\* The account's fallback credits are a fact of its configuration: they go to the admin start's check (AdminStart) and
\* mark nothing (create_or_update_session).
SetFallback(s, val) ==
    /\ openTurns[s] = 0
    /\ hasFallback' = [hasFallback EXCEPT ![s] = val]
    /\ quotaZero' = [quotaZero EXCEPT ![s] = IF val THEN FALSE ELSE @]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

\* The person's own prompt: never held or refused for credits or a 0% window, held or not, fallback or not; it is
\* the check, and it lifts nothing (v1 supervisor.cpp:867 and 927-932). Only a sign-in hold refuses it.
\* It takes the owed wake with it: the limit's "go on" goes no more (v1 supervisor.cpp:933-938, 2441-2444). Behind a
\* request that waits it lets that one go and takes its place in the queue, which so stays as long.
OpenHumanTurn(s) ==
    /\ openWake' = [openWake EXCEPT ![s] = FALSE]
    /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
    /\ turnsTotal < MaxTurns
    /\ OpenFailures => (queueLen[s] = 0 \/ AtLimit(s) \/ Fault = "submitskips")
    /\ ~signInHeld[s]
    /\ IF Fault = "overlappingturns" THEN openTurns[s] <= 1 ELSE openTurns[s] = 0
    /\ turnsTotal' = turnsTotal + 1
    /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
    /\ driverDown' = [driverDown EXCEPT ![s] = FALSE]
    /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
    /\ openTurns' = [openTurns EXCEPT ![s] = @ + 1]
    /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ UNCHANGED <<clock, crashes, queueLen, children, creditsOut, quotaZero, hasFallback, resetAt,
                 signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait>>
    /\ OpenClearsSteers(s)
    /\ UNCHANGED <<queuedTotal, fromQueue>>
    /\ LET lets == OpenFailures /\ AtLimit(s) IN
       /\ openedId' = IF lets THEN [openedId EXCEPT ![s] = Head(q[s]).id]
                       ELSE IF OpenFailures THEN [openedId EXCEPT ![s] = nextId[s]] ELSE openedId
       /\ q' = IF lets THEN [q EXCEPT ![s] = Append(Tail(@), [id |-> nextId[s], big |-> FALSE, grown |-> FALSE])] ELSE q
    /\ nextId' = IF OpenFailures THEN [nextId EXCEPT ![s] = @ + 1] ELSE nextId
    /\ UNCHANGED <<tooLargeKept, noticed>>
    \* The person's prompt ends the stop and goes first (submit_prompt, stop_rule.h).
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ UNCHANGED wakesQueued
    /\ Commit(s)
    /\ SendTurn(s)
    /\ UNCHANGED steerAfterCommit

\* A prompt submitted while a turn is open, or (OpenFailures) while prompts wait with none open: it goes behind
\* them. One whose line could never be sent (big) is refused at once, never queued (queued_prompt_fits).
QueuePrompt(s, big) ==
    /\ openTurns[s] = 1 \/ (OpenFailures /\ queueLen[s] > 0)
    /\ queueLen[s] < 4
    /\ queuedTotal[s] < MaxTurns
    /\ big => OpenFailures
    /\ IF big /\ Fault # "noencodedcheck"
       THEN UNCHANGED vars
       ELSE /\ queueLen' = [queueLen EXCEPT ![s] = @ + 1]
            /\ queuedTotal' = [queuedTotal EXCEPT ![s] = @ + 1]
            /\ q' = IF OpenFailures
                    THEN [q EXCEPT ![s] = Append(@, [id |-> nextId[s], big |-> big, grown |-> FALSE])]
                    ELSE q
            /\ nextId' = IF OpenFailures THEN [nextId EXCEPT ![s] = @ + 1] ELSE nextId
            /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                         cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, fromQueue, steerKept,
                         steerKeptHist, ackAwait, steerLive, openedId, tooLargeKept, noticed, peerSteered,
                         wakeVars>>
            /\ Commit(s)
            /\ UNCHANGED <<sentSeq, steerAfterCommit>>

\* Output of the open turn (a child it started, a tool line: mark_turn_answered) is its answer, as text is: the credits
\* are back (v1 supervisor.cpp:1448-1450, 1531-1533; markTurnAnswered). With no turn open it answers nothing.
AnsweredIf(s, cond) ==
    /\ creditsOut' = [creditsOut EXCEPT ![s] = IF cond THEN FALSE ELSE @]
    /\ resetAt' = [resetAt EXCEPT ![s] = IF cond THEN 0 ELSE @]

SpawnChild(s) ==
    /\ driverAlive[s]
    /\ children[s] < 2
    /\ children' = [children EXCEPT ![s] = @ + 1]
    /\ AnsweredIf(s, openTurns[s] = 1)
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 quotaZero, hasFallback, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

\* The last child ending with no turn open is the driver's wake (v1 src/server/supervisor.cpp:1475-1498, wakeable
\* :1933-1939; DriverSessionManager::take_driver_wake): dropped while prompts wait or the account is signed out (the
\* driver gives the next turn what it held); kept through a credits hold (wakePending, held_wake); dropped with the
\* driver down; otherwise it opens a wake turn in the same step. The faulty walk strandchildwake (only wakePending, no
\* turn: v2 before this row, audit F-H9) is refused by the trace's Matches.
FinishChild(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ LET wake  == children[s] = 1 /\ openTurns[s] = 0 /\ ~stoppedChildren[s]
           drop  == (queueLen[s] > 0 /\ ~AtLimit(s)) \/ signInHeld[s] \/ (stopped[s] /\ Fault # "wakeonstopped")
           kept  == wake /\ ~drop /\ (IsHeld(s) \/ AtLimit(s))
           opens == wake /\ ~drop /\ ~IsHeld(s) /\ ~AtLimit(s) /\ ~driverDown[s]
       IN /\ opens => turnsTotal < MaxTurns
          /\ wakePending' = [wakePending EXCEPT ![s] = IF opens THEN FALSE ELSE IF kept THEN TRUE ELSE @]
          /\ openWake' = [openWake EXCEPT ![s] = opens \/ @]
          /\ IF opens
             THEN /\ turnsTotal' = turnsTotal + 1
                  /\ openTurns' = [openTurns EXCEPT ![s] = 1]
                  /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
                  /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
                  /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
                  /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
                  /\ OpenClearsSteers(s)
                  /\ UNCHANGED <<queuedTotal, fromQueue>>
                  /\ UNCHANGED qVars
                  /\ SendTurn(s)
             ELSE /\ UNCHANGED <<turnsTotal, openTurns, turnSeq, durableLive, returnCarried, inFlightSteers>>
                  /\ UNCHANGED steerVars
                  /\ UNCHANGED sentSeq
    /\ AnsweredIf(s, openTurns[s] = 1 /\ children'[s] > 0)
    /\ UNCHANGED <<clock, crashes, driverAlive, queueLen,
                 quotaZero, hasFallback, driverDown,
                 signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait>>
    /\ Commit(s)
    /\ UNCHANGED steerAfterCommit

\* A child of a harness that never wakes its AI (Antigravity keeps the prompt open while its sub-agents run; v1
\* backends.py:3134, driver.py:164) ends: its count only.
FinishChildQuiet(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ AnsweredIf(s, openTurns[s] = 1 /\ children'[s] > 0)
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 quotaZero, hasFallback, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

CompleteTurnOk(s) ==
    /\ openTurns[s] = 1
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = FALSE]
    /\ resetAt' = [resetAt EXCEPT ![s] = 0]
    /\ UNCHANGED quotaZero
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ returnOwed' = [returnOwed EXCEPT ![s] = IF returnCarried[s] THEN 0 ELSE @]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen,
                 children, hasFallback, wakePending, driverDown, signInHeld, cliActive, cliPrev,
                 cliVerified, cliCanaryOk, cliUpdating>>
    /\ TurnEndsSteers(s)
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

\* The open turn's usage limit, with a reset time ahead (timed) or none: out of credits, fallback credits or not. A
\* report with no time keeps the time already known (v1 Credits::limitReported, ResetKept). With the reset ahead the
\* start is held (driverDown, v1 held_). Its request goes back to the front of the queue in the same commit: that is
\* what goes on, and no wake of the limit's own is owed (limit_moves.cpp).
HitQuotaLimit(s, timed) ==
    /\ openTurns[s] = 1
    /\ clock < MaxTime
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = TRUE]
    /\ UNCHANGED quotaZero
    /\ resetAt' = [resetAt EXCEPT ![s] = IF timed THEN clock + 1 ELSE @]
    /\ driverDown' = [driverDown EXCEPT ![s] = IF resetAt'[s] > clock THEN TRUE ELSE @]
    /\ queueLen' = [queueLen EXCEPT ![s] = @ + 1]
    /\ queuedTotal' = [queuedTotal EXCEPT ![s] = @ + 1]
    /\ q' = IF OpenFailures THEN [q EXCEPT ![s] = <<[id |-> IF openWake[s] THEN 0 ELSE openedId[s], big |-> FALSE, grown |-> FALSE]>> \o @] ELSE q
    /\ openedId' = [openedId EXCEPT ![s] = IF OpenFailures /\ @ > 0 /\ ~openWake[s] THEN @ - 1 ELSE @]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, wakePending,
                 children, hasFallback, signInHeld, returnOwed, cliActive, cliPrev,
                 cliVerified, cliCanaryOk, cliUpdating>>
    /\ ackAwait' = [ackAwait EXCEPT ![s] = FALSE]
    /\ steerLive' = [steerLive EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<fromQueue, steerKept, steerKeptHist, peerSteered, nextId, tooLargeKept, noticed, wakeVars>>
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

LiftCreditHoldWake(s) ==
    /\ openWake' = [openWake EXCEPT ![s] = TRUE]
    /\ wakePending[s]
    /\ openTurns[s] = 0
    /\ turnsTotal < MaxTurns
    /\ IF Fault = "wakewhilethrottled"
       THEN /\ IsHeld(s)
            /\ openTurns' = [openTurns EXCEPT ![s] = 1]
            /\ turnsTotal' = turnsTotal + 1
            /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
            /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
            /\ driverDown' = driverDown
            /\ creditsOut' = creditsOut
            /\ quotaZero' = quotaZero
            /\ resetAt' = resetAt
            /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
            /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
            /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
            /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
       ELSE /\ ~IsHeld(s) /\ ~AtLimit(s)
            \* Never on a stopped AI, nor one signed out (check_session_credit_reset; the witness wakesignedout drops
            \* the second).
            /\ ~stopped[s]
            /\ (Fault # "wakesignedout" => ~signInHeld[s])
            /\ openTurns' = [openTurns EXCEPT ![s] = 1]
            /\ turnsTotal' = turnsTotal + 1
            /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
            /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
            /\ driverDown' = [driverDown EXCEPT ![s] = FALSE]
            /\ UNCHANGED <<creditsOut, quotaZero, resetAt>>
            /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
            /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
            /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
            /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ UNCHANGED <<clock, crashes, queueLen, children, hasFallback, signInHeld, returnOwed,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait>>
    /\ OpenClearsSteers(s)
    /\ UNCHANGED <<queuedTotal, fromQueue>>
    /\ UNCHANGED qVars
    /\ Commit(s)
    /\ SendTurn(s)
    /\ UNCHANGED steerAfterCommit

\* The oldest that waits leaves the queue as its turn opens, in a step that has other ways to end too.
FromQueue(s, takes) ==
    /\ queueLen' = [queueLen EXCEPT ![s] = IF takes THEN @ - 1 ELSE @]
    /\ fromQueue' = [fromQueue EXCEPT ![s] = IF takes THEN @ + 1 ELSE @]
    /\ q' = IF OpenFailures /\ takes THEN [q EXCEPT ![s] = Tail(@)] ELSE q
    /\ openedId' = IF OpenFailures /\ takes THEN [openedId EXCEPT ![s] = Head(q[s]).id] ELSE openedId
    /\ UNCHANGED <<queuedTotal, nextId, tooLargeKept, noticed, wakeVars>>

\* The engine's tick for a session out of credits (check_session_credit_reset): once its reset time has passed,
\* the hold is lifted and the driver is no longer down; the request the limit refused opens its turn, else a wake owed. The out stays until a turn answers. Committed
\* (the open's commit, or the session's) before the wake's line is sent.
CreditReset(s) ==
    /\ creditsOut[s]
    /\ resetAt[s] > 0 /\ resetAt[s] <= clock
    /\ UNCHANGED <<creditsOut, resetAt>>
    /\ LET may  == openTurns[s] = 0 /\ ~signInHeld[s] /\ ~stopped[s] /\ turnsTotal < MaxTurns
           cut  == may /\ queueLen[s] > 0
           wake == may /\ (cut \/ wakePending[s]) IN
       /\ driverDown' = [driverDown EXCEPT ![s] = IF signInHeld[s] THEN @ ELSE FALSE]
       /\ openWake' = [openWake EXCEPT ![s] = IF cut THEN FALSE ELSE wake \/ @]
       /\ FromQueue(s, cut)
       /\ IF wake
          THEN /\ openTurns' = [openTurns EXCEPT ![s] = 1]
               /\ turnsTotal' = turnsTotal + 1
               /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
               /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
               /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
               /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
               /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
               /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
               /\ OpenClearsSteers(s)
               /\ SendTurn(s)
          ELSE /\ UNCHANGED <<openTurns, turnsTotal, turnSeq, wakePending, driverAlive, durableLive, returnCarried,
                             inFlightSteers, steerKept, steerKeptHist, ackAwait, steerLive, peerSteered, sentSeq>>
    /\ UNCHANGED <<clock, crashes, children, quotaZero, hasFallback, signInHeld, returnOwed, cliActive,
                 cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait>>
    /\ Commit(s)
    /\ UNCHANGED steerAfterCommit

\* A quota row is a reading: it is recorded (the admin start's 0% check reads it) and never makes the AI out of credits
\* or brings the credits back (v1 supervisor.cpp:1299-1306).
MeterUpdate(s, isZero) ==
    /\ driverAlive[s]
    /\ openTurns[s] = 0
    /\ quotaZero' = [quotaZero EXCEPT ![s] = isZero /\ ~hasFallback[s]]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 queueLen, children, creditsOut, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

\* An admin start: refused while out of credits, fallback credits or not, and at a 0% window unless the account has
\* fallback credits (v1 Supervisor::adminStartable, supervisor.cpp:999-1004; Hub::zeroQuotaWindow).
AdminStart(s) ==
    /\ driverDown[s]
    /\ IF creditsOut[s] \/ (quotaZero[s] /\ ~hasFallback[s])
       THEN IF Fault = "adminstartzero"
            THEN driverDown' = [driverDown EXCEPT ![s] = FALSE]
            ELSE UNCHANGED driverDown
       ELSE driverDown' = [driverDown EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, signInHeld,
                 returnOwed, returnCarried, cliActive, cliPrev, cliVerified, cliCanaryOk,
                 cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

CrashOrCutDriver(s) ==
    /\ crashes < MaxCrashes
    /\ driverAlive[s] \/ durableLive[s]
    /\ crashes' = crashes + 1
    /\ driverAlive' = [driverAlive EXCEPT ![s] = FALSE]
    /\ durableLive' = [durableLive EXCEPT ![s] = FALSE]
    /\ driverDown' = [driverDown EXCEPT ![s] = TRUE]
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ children' = [children EXCEPT ![s] = 0]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ LET hadWork == (openTurns[s] > 0 \/ children[s] > 0 \/ durableLive[s] \/ returnCarried[s]) IN
       /\ returnOwed' = [returnOwed EXCEPT ![s] = IF hadWork /\ (openTurns[s] > 0 \/ @ = 0) THEN @ + 1 ELSE @]
       /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<openWake, clock, turnsTotal, turnSeq, queueLen, creditsOut, quotaZero, hasFallback,
                 resetAt, wakePending, signInHeld, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating>>
    /\ OpenClearsSteers(s)  \* a new adapter: its lists, which the session copies, start empty
    /\ UNCHANGED <<openWake, queuedTotal, fromQueue>>
    /\ UNCHANGED qVars
    \* Then its commit. The driver is gone either way (a fact, not a decision): a commit the store fails is a
    \* fail-stop that has already ended the turn in memory, as recovery will from the store's record (its open turn
    \* and durable_live) on the next start (handle_driver_crash, poll_session's exit path; row 3.8).
    /\ \/ Commit(s)
       \/ CommitFailures /\ storeOk' = FALSE /\ UNCHANGED <<storedOpen, storedSeq, storedOut>>
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

TryUpdateCli(ver, canary) ==
    /\ QuietAll
    /\ ~cliUpdating
    /\ LET cand == IF cliActive = 1 THEN 2 ELSE 1 IN
       /\ cliVerified' = [cliVerified EXCEPT ![cand] = ver]
       /\ cliCanaryOk' = [cliCanaryOk EXCEPT ![cand] = canary]
       /\ IF ver /\ canary
          THEN /\ cliPrev' = cliActive
               /\ cliActive' = cand
          ELSE IF Fault = "unverifiedcli"
          THEN /\ cliPrev' = cliActive
               /\ cliActive' = cand
          ELSE /\ UNCHANGED <<openWake, cliPrev, cliActive>>
       /\ cliUpdating' = FALSE
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

BeginMcpWait(s) ==
    /\ openTurns[s] = 1
    /\ ~mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = TRUE]
    /\ AnsweredIf(s, TRUE)
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, quotaZero, hasFallback, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

PersonSteerPreemptMcp(s) ==
    /\ openTurns[s] = 1
    /\ mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = IF @ = 0 THEN 1 ELSE @]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ steerAfterCommit' = [steerAfterCommit EXCEPT ![s] = TRUE]
    /\ UNCHANGED sentSeq

KillChild(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ AnsweredIf(s, openTurns[s] = 1 /\ children'[s] > 0)
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 quotaZero, hasFallback, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

BackToBackSteer(s) ==
    /\ openTurns[s] = 1
    /\ IF Fault = "concurrentsteer"
       THEN inFlightSteers' = [inFlightSteers EXCEPT ![s] = 2]
       ELSE UNCHANGED inFlightSteers
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ steerAfterCommit' = [steerAfterCommit EXCEPT ![s] = TRUE]
    /\ UNCHANGED sentSeq

\* Another AI's message steered into the open turn (the engine's bus delivery, steer_open_turn with person false). Held
\* for credits, nothing but the person's own words go: it waits for the reset, the person's open turn notwithstanding
\* (v1 Drivers::preparePrompt, drivers.cpp:1268-1277). The walk's harness takes a steer at once, so no steer is left in
\* flight. Fault "peersteerwhileheld" steers while held.
PeerSteer(s) ==
    /\ openTurns[s] = 1
    /\ (~IsHeld(s) \/ Fault = "peersteerwhileheld")
    /\ peerSteered' = [peerSteered EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED <<queuedTotal, fromQueue, steerKept, steerKeptHist, ackAwait, steerLive>>
    /\ UNCHANGED qVars
    /\ Commit(s)
    /\ steerAfterCommit' = [steerAfterCommit EXCEPT ![s] = TRUE]
    /\ UNCHANGED sentSeq

\* Done, or an admin start, opens a turn with the queue's oldest prompt (drain_queue_internal). The queue here is the
\* person's: credits never hold it, only a held start does (driverDown after a timed limit, v1 held_).
TakeQueued(s) ==
    /\ openWake' = [openWake EXCEPT ![s] = FALSE]
    /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
    /\ openTurns[s] = 0
    /\ queueLen[s] > 0
    /\ turnsTotal < MaxTurns
    /\ ~driverDown[s]
    /\ ~signInHeld[s]
    /\ ~stopped[s]
    /\ ~AtLimit(s)
    /\ OpenFailures => ~Head(q[s]).big
    /\ q' = IF OpenFailures THEN [q EXCEPT ![s] = Tail(@)] ELSE q
    /\ openedId' = IF OpenFailures THEN [openedId EXCEPT ![s] = Head(q[s]).id] ELSE openedId
    /\ UNCHANGED <<nextId, tooLargeKept, noticed>>
    /\ turnsTotal' = turnsTotal + 1
    /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
    /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
    /\ openTurns' = [openTurns EXCEPT ![s] = 1]
    /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ queueLen' = [queueLen EXCEPT ![s] = @ - 1]
    /\ fromQueue' = [fromQueue EXCEPT ![s] = @ + 1]
    /\ OpenClearsSteers(s)
    /\ UNCHANGED <<clock, crashes, children, creditsOut, quotaZero, hasFallback, resetAt,
                 driverDown, signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, queuedTotal>>
    /\ UNCHANGED wakeVars
    /\ Commit(s)
    /\ SendTurn(s)
    /\ UNCHANGED steerAfterCommit

\* A turn that fails to open: its line is over the harness's cap, or its write fails. The open rolls back,
\* so nothing changes (open_turn_internal's restore_in_memory; drain_queue_internal puts the prompt back).
OpenFails(s) ==
    /\ openTurns[s] = 0
    /\ IF Fault = "losequeued" /\ queueLen[s] > 0
       THEN /\ queueLen' = [queueLen EXCEPT ![s] = @ - 1]
            /\ q' = [q EXCEPT ![s] = Tail(@)]
       ELSE UNCHANGED <<openWake, queueLen, q>>
    /\ UNCHANGED <<openWake, nextId, openedId, tooLargeKept, noticed>>
    /\ IF Fault = "openwipessteers"
       THEN steerKept' = [steerKept EXCEPT ![s] = FALSE]
       ELSE UNCHANGED steerKept
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue,
                 steerKeptHist, ackAwait, steerLive, peerSteered>>
    /\ UNCHANGED wakeVars
    /\ UNCHANGED storeVars

\* A steer's line is written into the open turn (ok), or refused for size or its write fails (~ok): then the
\* adapter forgets the steer it recorded as it encoded the line (forget_unsent_steer).
SteerWrite(s, ok) ==
    /\ openTurns[s] = 1
    /\ ~ackAwait[s]
    /\ IF ok
       THEN /\ ackAwait' = [ackAwait EXCEPT ![s] = TRUE]
            /\ steerLive' = [steerLive EXCEPT ![s] = TRUE]
       ELSE /\ ackAwait' = [ackAwait EXCEPT ![s] = (Fault = "phantomsteer")]
            /\ UNCHANGED steerLive
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue,
                 steerKept, steerKeptHist, peerSteered>>
    /\ UNCHANGED qVars
    /\ Commit(s)
    /\ steerAfterCommit' = IF ok THEN [steerAfterCommit EXCEPT ![s] = TRUE] ELSE steerAfterCommit
    /\ UNCHANGED sentSeq

\* The harness acks the steer (taken in, or given back as refused at the turn's end): it is recorded.
SteerSettled(s) ==
    /\ ackAwait[s]
    /\ ackAwait' = [ackAwait EXCEPT ![s] = FALSE]
    /\ steerLive' = [steerLive EXCEPT ![s] = FALSE]
    /\ steerKept' = [steerKept EXCEPT ![s] = TRUE]
    /\ steerKeptHist' = [steerKeptHist EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, peerSteered>>
    /\ UNCHANGED qVars
    /\ UNCHANGED storeVars

\* The queue's oldest grows over the cap after it was queued: a RETURNED notice owed since goes with it.
HeadGrows(s) ==
    /\ queueLen[s] > 0
    /\ ~Head(q[s]).big
    /\ q' = [q EXCEPT ![s][1].big = TRUE, ![s][1].grown = TRUE]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept,
                 steerKeptHist, ackAwait, steerLive, nextId, openedId, tooLargeKept, noticed, peerSteered>>
    /\ UNCHANGED wakeVars
    /\ UNCHANGED storeVars

\* The open of a queued prompt whose line is over the cap is refused: it can never be sent, so it leaves the
\* queue with a notice the person sees (drain_queue_internal), and is never tried again.
OpenTooLarge(s) ==
    /\ openTurns[s] = 0
    /\ queueLen[s] > 0
    /\ Head(q[s]).big
    /\ IF Fault = "retrytoolarge"
       THEN /\ tooLargeKept' = [tooLargeKept EXCEPT ![s] = TRUE]
            /\ UNCHANGED <<openWake, queueLen, q, noticed>>
       ELSE /\ queueLen' = [queueLen EXCEPT ![s] = @ - 1]
            /\ q' = [q EXCEPT ![s] = Tail(@)]
            /\ noticed' = [noticed EXCEPT ![s] = @ + 1]
            /\ UNCHANGED tooLargeKept
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept,
                 steerKeptHist, ackAwait, steerLive, nextId, openedId, peerSteered>>
    /\ UNCHANGED wakeVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

\* The person's stop with no turn open and nothing queued (blank_slate; a stop mid-turn, and the queue it drops, are
\* AppRestart.tla's): stopped, a held wake dropped, and the driver ended with its children (end_stopped_driver).
PersonStop(s) ==
    /\ openTurns[s] = 0
    /\ queueLen[s] = 0
    /\ ~stopped[s]
    /\ stopped' = [stopped EXCEPT ![s] = TRUE]
    /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
    /\ LET ends == Fault \notin {"stopkeepsdriver", "wakeonstopped"} IN  \* a stopped driver that is gone wakes nobody
       /\ driverAlive' = [driverAlive EXCEPT ![s] = @ /\ ~ends]
       /\ durableLive' = [durableLive EXCEPT ![s] = @ /\ ~ends]
       /\ children' = [children EXCEPT ![s] = IF ends THEN 0 ELSE @]
       /\ returnCarried' = [returnCarried EXCEPT ![s] = @ /\ ~ends]
       /\ mcpWait' = [mcpWait EXCEPT ![s] = @ /\ ~ends]
       /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = IF ends THEN 0 ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, driverDown,
                 signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, wakesQueued>>
    /\ UNCHANGED <<queuedTotal, fromQueue, steerKept, steerKeptHist, ackAwait, steerLive, openWake, peerSteered>>
    /\ UNCHANGED <<q, nextId, openedId, tooLargeKept, noticed>>
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

\* The harness's own wake (proto::Wake; take_driver_wake), as v1's Supervisor takes it (supervisor.cpp:1475-1498):
\* dropped when it crosses a turn or prompts wait, or the AI is stopped or signed out, or its driver is down; kept
\* through a credits hold; else it opens a wake turn. Witnesses: queuewake (queued behind the open turn, v2 before row
\* 2.7) is refused by WakeNeverQueued; wakeonstopped (opened on a stopped AI, audit F-M2) by StoppedOpensNothing.
DriverWake(s) ==
    /\ driverAlive[s]
    /\ LET drop   == openTurns[s] = 1 \/ (queueLen[s] > 0 /\ ~AtLimit(s)) \/ (signInHeld[s] /\ Fault # "wakesignedout") \/ (stopped[s] /\ Fault # "wakeonstopped")
           kept   == ~drop /\ (IsHeld(s) \/ AtLimit(s))
           opens  == ~drop /\ ~IsHeld(s) /\ ~AtLimit(s) /\ (~driverDown[s] \/ (signInHeld[s] /\ Fault = "wakesignedout"))
           queues == Fault = "queuewake" /\ openTurns[s] = 1
       IN /\ opens => turnsTotal < MaxTurns
          /\ wakesQueued' = [wakesQueued EXCEPT ![s] = IF queues THEN @ + 1 ELSE @]
          /\ wakePending' = [wakePending EXCEPT ![s] = IF opens THEN FALSE ELSE IF kept \/ queues THEN TRUE ELSE @]
          /\ openWake' = [openWake EXCEPT ![s] = opens \/ @]
          /\ IF opens
             THEN /\ turnsTotal' = turnsTotal + 1
                  /\ openTurns' = [openTurns EXCEPT ![s] = 1]
                  /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
                  /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
                  /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
                  /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
                  /\ OpenClearsSteers(s)
                  /\ SendTurn(s)
             ELSE /\ UNCHANGED <<turnsTotal, openTurns, turnSeq, durableLive, returnCarried, inFlightSteers>>
                  /\ UNCHANGED <<steerKept, steerKeptHist, ackAwait, steerLive, peerSteered, sentSeq>>
    /\ UNCHANGED <<clock, crashes, driverAlive, queueLen, children, creditsOut, quotaZero, hasFallback, resetAt,
                 driverDown, signInHeld, returnOwed, cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait,
                 stopped>>
    /\ UNCHANGED <<queuedTotal, fromQueue>>
    /\ UNCHANGED <<q, nextId, openedId, tooLargeKept, noticed>>
    /\ Commit(s)
    /\ UNCHANGED steerAfterCommit

\* The account is signed out under the open turn (Error NoCredential): the turn ends, the AI is held for a sign-in.
SignOut(s) ==
    /\ openTurns[s] = 1
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ signInHeld' = [signInHeld EXCEPT ![s] = TRUE]
    /\ driverDown' = [driverDown EXCEPT ![s] = TRUE]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen, children, creditsOut,
                 quotaZero, hasFallback, resetAt, wakePending, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating>>
    /\ TurnEndsSteers(s)
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

\* The person signs in (resume_after_sign_in): the hold lifts and the driver is up unless the credits hold it; what
\* waits first opens its turn, else a wake pending from a usage limit (row 2.8's), never a driver's wake (dropped on
\* arrival, DriverWake).
SignIn(s) ==
    /\ signInHeld[s]
    /\ signInHeld' = [signInHeld EXCEPT ![s] = FALSE]
    /\ LET up    == ~IsHeld(s)
           may   == up /\ openTurns[s] = 0 /\ ~stopped[s] /\ turnsTotal < MaxTurns
           waits == may /\ queueLen[s] > 0
           opens == may /\ (waits \/ wakePending[s])
       IN /\ driverDown' = [driverDown EXCEPT ![s] = IF up THEN FALSE ELSE @]
          /\ openWake' = [openWake EXCEPT ![s] = IF waits THEN FALSE ELSE opens \/ @]
          /\ FromQueue(s, waits)
          /\ IF opens
             THEN /\ turnsTotal' = turnsTotal + 1
                  /\ openTurns' = [openTurns EXCEPT ![s] = 1]
                  /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
                  /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
                  /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
                  /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
                  /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
                  /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
                  /\ OpenClearsSteers(s)
                  /\ SendTurn(s)
             ELSE /\ UNCHANGED <<turnsTotal, openTurns, turnSeq, wakePending, durableLive, driverAlive, returnCarried,
                                 inFlightSteers>>
                  /\ UNCHANGED <<steerKept, steerKeptHist, ackAwait, steerLive, peerSteered, sentSeq>>
    /\ UNCHANGED <<clock, crashes, children, creditsOut, quotaZero, hasFallback, resetAt,
                 returnOwed, cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait>>
    /\ Commit(s)
    /\ UNCHANGED steerAfterCommit

\* A reply or reading on s says the account has credits (clear_account_credits, row 3.8 DRV-3): the account's book
\* is released, then each held session on it is released and committed, and only then may one be woken
\* (LiftCreditHoldWake). Every session here shares one account; one whose own 0% reading stands is left to
\* MeterUpdate.
Released(t) == creditsOut[t] /\ ~quotaZero[t]
ReleaseAccount(s) ==
    /\ \E t \in Sessions: Released(t)
    /\ creditsOut' = [t \in Sessions |-> IF Released(t) THEN FALSE ELSE creditsOut[t]]
    /\ resetAt' = [t \in Sessions |-> IF Released(t) THEN 0 ELSE resetAt[t]]
    /\ driverDown' = [t \in Sessions |-> IF Released(t) /\ ~signInHeld[t] THEN FALSE ELSE driverDown[t]]
    /\ storedOpen' = [t \in Sessions |-> IF Released(t) THEN openTurns[t] ELSE storedOpen[t]]
    /\ storedSeq' = [t \in Sessions |-> IF Released(t) THEN turnSeq[t] ELSE storedSeq[t]]
    /\ storedOut' = [t \in Sessions |-> IF Released(t) THEN FALSE ELSE storedOut[t]]
    /\ UNCHANGED <<storeOk, sentSeq, steerAfterCommit>>
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, quotaZero, hasFallback, wakePending, signInHeld, returnOwed, returnCarried,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED openWake
    /\ UNCHANGED steerVars

\* Row 3.8, as v1 (src/server/server.cpp:3180): a commit the store fails (an I/O error), at whatever action of s
\* met it. The store refuses every later commit; nothing of that action is written to a driver, woken or told, and
\* the engine stops (Next takes no action after it) to start again from the store. Each reversed witness does one
\* of those after the failure, as the code did before row 3.8:
\*   sendafterfail   the turn's line reaches the driver (open_turn_internal wrote before it committed, DRV-1)
\*   steerafterfail  a steer's line reaches the driver (push_pending_steers wrote before the commit, DRV-2)
\*   wakeafterfail   another session on the account has its hold lifted and is woken (clear_account_credits, DRV-3)
\*   tellafterfail   the turn is shown closed (Done's end applied in memory before its commit, DRV-4)
FailStop(s) ==
    /\ storeOk' = FALSE
    /\ UNCHANGED <<storedOpen, storedSeq, storedOut>>
    /\ CASE Fault = "sendafterfail" /\ openTurns[s] = 0 /\ turnSeq[s] < MaxTurns ->
              /\ sentSeq' = [sentSeq EXCEPT ![s] = turnSeq[s] + 1]
              /\ UNCHANGED <<steerAfterCommit, ackAwait, steerLive, creditsOut, openTurns>>
         [] Fault = "steerafterfail" /\ openTurns[s] = 1 /\ ~ackAwait[s] ->
              /\ ackAwait' = [ackAwait EXCEPT ![s] = TRUE]
              /\ steerLive' = [steerLive EXCEPT ![s] = TRUE]
              /\ steerAfterCommit' = [steerAfterCommit EXCEPT ![s] = FALSE]
              /\ UNCHANGED <<sentSeq, creditsOut, openTurns>>
         [] Fault = "wakeafterfail" /\ \E t \in Sessions \ {s}: creditsOut[t] /\ turnSeq[t] < MaxTurns ->
              \E t \in Sessions \ {s}:
                  /\ creditsOut[t] /\ turnSeq[t] < MaxTurns
                  /\ creditsOut' = [creditsOut EXCEPT ![t] = FALSE]
                  /\ sentSeq' = [sentSeq EXCEPT ![t] = turnSeq[t] + 1]
                  /\ UNCHANGED <<steerAfterCommit, ackAwait, steerLive, openTurns>>
         [] Fault = "tellafterfail" /\ openTurns[s] = 1 ->
              /\ openTurns' = [openTurns EXCEPT ![s] = 0]
              /\ UNCHANGED <<sentSeq, steerAfterCommit, ackAwait, steerLive, creditsOut>>
         [] OTHER -> UNCHANGED <<sentSeq, steerAfterCommit, ackAwait, steerLive, creditsOut, openTurns>>
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen, children, quotaZero,
                 hasFallback, resetAt, wakePending, driverDown, signInHeld, returnOwed, returnCarried, cliActive,
                 cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue,
                 steerKept, steerKeptHist, openWake, peerSteered>>
    /\ UNCHANGED qVars

DriverStep ==
    \/ CommitFailures /\ storeOk /\ (\E s \in Sessions: FailStop(s) \/ ReleaseAccount(s))
    \/ storeOk /\ Tick
    \/ storeOk /\ \E s \in Sessions:
        \/ SetFallback(s, TRUE)
        \/ SetFallback(s, FALSE)
        \/ OpenHumanTurn(s)
        \/ QueuePrompt(s, FALSE)
        \/ QueuePrompt(s, TRUE)
        \/ SpawnChild(s)
        \/ FinishChild(s)
        \/ FinishChildQuiet(s)
        \/ PersonStop(s)
        \/ DriverWake(s)
        \/ SignOut(s)
        \/ SignIn(s)
        \/ CompleteTurnOk(s)
        \/ HitQuotaLimit(s, TRUE)
        \/ HitQuotaLimit(s, FALSE)
        \/ MeterUpdate(s, TRUE)
        \/ MeterUpdate(s, FALSE)
        \/ LiftCreditHoldWake(s)
        \/ CreditReset(s)
        \/ AdminStart(s)
        \/ CrashOrCutDriver(s)
        \/ BeginMcpWait(s)
        \/ PersonSteerPreemptMcp(s)
        \/ KillChild(s)
        \/ BackToBackSteer(s)
        \/ PeerSteer(s)
        \/ OpenFailures /\ TakeQueued(s)
        \/ OpenFailures /\ OpenFails(s)
        \/ OpenFailures /\ SteerWrite(s, TRUE)
        \/ OpenFailures /\ SteerWrite(s, FALSE)
        \/ OpenFailures /\ SteerSettled(s)
        \/ OpenFailures /\ HeadGrows(s)
        \/ OpenFailures /\ OpenTooLarge(s)
    \/ storeOk /\ \E ver \in BOOLEAN, can \in BOOLEAN: TryUpdateCli(ver, can)

\* PersonStop here is idle. AppOwedWork covers a turn still stopping.
\* Opening a new turn alone leaves its predecessor's children cancelled.
\* A count increase during the new turn is evidence of fresh work.
ChildCancellation ==
    stoppedChildren' = [s \in Sessions |->
        children'[s] > 0 /\
        (stopped'[s] \/ (stoppedChildren[s] /\ ~(openTurns[s] > 0 /\ children'[s] > children[s])))]

Next == DriverStep /\ ChildCancellation

Spec == Init /\ [][Next]_vars

\* Pure real-state safety invariants (zero shadow fields, zero fault flags):
OneTurn == \A s \in Sessions: openTurns[s] <= 1
\* While held nothing but the person's own prompt goes: no wake turn is open while the account is held, and no other
\* AI's message has been steered into the turn that is open.
NothingSentWhileHeld == \A s \in Sessions: (IsHeld(s) /\ openTurns[s] = 1) => (~openWake[s] /\ ~peerSteered[s])
\* A stopped driver with no credits stays marked down. The steps that may leave it startable: the reset time has passed
\* (CreditReset; the out stays until a turn answers), its hold is released, or the person signed the account in.
NoCredits(s) == (creditsOut[s] \/ (quotaZero[s] /\ ~hasFallback[s])) /\ ~driverAlive[s]
AdminStartRespectsZeroQuota ==
    [][\A s \in Sessions: (NoCredits(s) /\ ~driverDown[s])' =>
          \/ NoCredits(s) /\ ~driverDown[s]
          \/ creditsOut[s] /\ (~creditsOut'[s] \/ (resetAt[s] > 0 /\ resetAt[s] <= clock))
          \/ signInHeld[s] /\ ~signInHeld'[s]
          \* The person's stop ended it: nothing starts it while they have the AI stopped, and what they send then may.
          \/ ~stopped[s] /\ stopped'[s]]_vars
VerifiedCliOnly == cliVerified[cliActive] /\ cliCanaryOk[cliActive]
SteersSerializedFifo == \A s \in Sessions: inFlightSteers[s] <= 1
ReturnCarriedRequiresOwed == \A s \in Sessions: returnCarried[s] => returnOwed[s] > 0
NoChildrenWhenDown == \A s \in Sessions: (~driverAlive[s]) => children[s] = 0
\* Row 2.7: a driver's wake is never queued (v1 drops one that crosses a send); only the person opens a turn of a
\* stopped AI, and a stop drops a held wake; nothing opens a turn of an AI signed out.
WakeNeverQueued == \A s \in Sessions: wakesQueued[s] = 0
StopEndsDriver == \A s \in Sessions: stopped[s] => ~driverAlive[s] /\ children[s] = 0
StoppedOpensNothing == \A s \in Sessions: stopped[s] => openTurns[s] = 0 /\ ~wakePending[s]
SignedOutOpensNothing == \A s \in Sessions: signInHeld[s] => openTurns[s] = 0
\* PR #1280 review: a failed open loses no queued prompt and no steer record; no phantom steer.
NoQueuedPromptLost == \A s \in Sessions: queuedTotal[s] = fromQueue[s] + queueLen[s] + noticed[s]
QueueMatches == OpenFailures => \A s \in Sessions: Len(q[s]) = queueLen[s]
\* Gap (a): a prompt is queued only if its line fits; one that grows over it after is not kept.
QueuedOnlyIfItFits == \A s \in Sessions: \A i \in 1..Len(q[s]): q[s][i].big => q[s][i].grown
TooLargeNeverKept == \A s \in Sessions: ~tooLargeKept[s]
\* Gap (b): a prompt never opens ahead of one queued before it.
OldestFirst == \A s \in Sessions: \A i \in 1..Len(q[s]): q[s][i].id > openedId[s] \/ (q[s][i].id = 0 /\ i = 1)      \* 0: a refused wake
SteerRecordsKept == \A s \in Sessions: steerKept[s] = steerKeptHist[s]
NoPhantomSteer == \A s \in Sessions: ackAwait[s] => steerLive[s]
\* Row 3.8: a turn's line reaches a driver only once its open is stored (DRV-1, and the wake of DRV-3); a steer's only
\* after its commit (DRV-2); memory lifts no hold the store still has (DRV-3) and shows the open turn as stored (DRV-4).
NothingSentUnlessStored == \A s \in Sessions: sentSeq[s] <= storedSeq[s]
SteerSentAfterCommit == \A s \in Sessions: steerLive[s] => steerAfterCommit[s]
HoldLiftStored == \A s \in Sessions: storedOut[s] => creditsOut[s]
\* The one exception: a crash whose commit failed (CrashOrCutDriver), its turn ended with its driver.
TurnShownIsStored == \A s \in Sessions: openTurns[s] = storedOpen[s] \/ (~storeOk /\ ~driverAlive[s] /\ openTurns[s] = 0)
=============================================================================
