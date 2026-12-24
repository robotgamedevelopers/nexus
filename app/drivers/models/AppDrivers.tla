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
                  "noencodedcheck", "retrytoolarge", "submitskips",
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
    queueLen,           \* [s -> 0..2]: queued human prompts (SessionSnapshot::queue.size())
    children,           \* [s -> 0..2]: background child agents (SessionSnapshot::child_count)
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
    storeOk,            \* BOOLEAN: the store takes commits (!Store::failed()); FALSE from a failed commit on (FailStop)
    storedOpen,         \* [s -> 0..2]: the store's record: open_turn != 0
    storedSeq,          \* [s -> 0..MaxTurns]: the store's record: next_turn - 1, the turns opened
    storedOut,          \* [s -> BOOLEAN]: the store's record: credits_out
    sentSeq,            \* [s -> 0..MaxTurns]: history: the last turn whose line reached the driver
    steerAfterCommit    \* [s -> BOOLEAN]: history: the session's record was committed just before the last steer line
                        \* was written (the steer itself is not in the record: pending steers are not serialized)

vars == <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
          children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
          signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified, cliCanaryOk,
          cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept, steerKeptHist,
          ackAwait, steerLive, q, nextId, openedId, tooLargeKept, noticed,
          storeOk, storedOpen, storedSeq, storedOut, sentSeq, steerAfterCommit>>

qVars == <<q, nextId, openedId, tooLargeKept, noticed>>
steerVars == <<queuedTotal, fromQueue, steerKept, steerKeptHist, ackAwait, steerLive, q, nextId, openedId,
               tooLargeKept, noticed>>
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
    /\ queueLen \in [Sessions -> 0..2]
    /\ children \in [Sessions -> 0..2]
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
    /\ storeOk = TRUE
    /\ storedOpen = ZeroMap
    /\ storedSeq = ZeroMap
    /\ storedOut = FalseMap
    /\ sentSeq = ZeroMap
    /\ steerAfterCommit = FalseMap

IsHeld(s) == creditsOut[s] /\ resetAt[s] > clock /\ ~hasFallback[s]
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

\* Done (or a quota cut) ends the turn: nothing is awaited; the records stay until a turn opens.
TurnEndsSteers(s) ==
    /\ ackAwait' = [ackAwait EXCEPT ![s] = FALSE]
    /\ steerLive' = [steerLive EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<queuedTotal, fromQueue, steerKept, steerKeptHist>>
    /\ UNCHANGED qVars

Tick ==
    /\ clock < MaxTime
    /\ clock' = clock + 1
    /\ UNCHANGED <<turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

SetFallback(s, val) ==
    /\ openTurns[s] = 0
    /\ hasFallback' = [hasFallback EXCEPT ![s] = val]
    /\ quotaZero' = [quotaZero EXCEPT ![s] = IF val THEN FALSE ELSE @]
    /\ driverDown' = [driverDown EXCEPT ![s] = IF (~val /\ (quotaZero[s] \/ creditsOut[s]) /\ ~driverAlive[s]) THEN TRUE ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, resetAt, wakePending,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

OpenHumanTurn(s) ==
    /\ turnsTotal < MaxTurns
    /\ OpenFailures => (queueLen[s] = 0 \/ Fault = "submitskips")
    /\ ~signInHeld[s]
    /\ ~IsHeld(s)
    /\ ~((quotaZero[s] \/ creditsOut[s]) /\ ~hasFallback[s])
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
                 wakePending, signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait>>
    /\ OpenClearsSteers(s)
    /\ UNCHANGED <<queuedTotal, fromQueue>>
    /\ openedId' = IF OpenFailures THEN [openedId EXCEPT ![s] = nextId[s]] ELSE openedId
    /\ nextId' = IF OpenFailures THEN [nextId EXCEPT ![s] = @ + 1] ELSE nextId
    /\ UNCHANGED <<q, tooLargeKept, noticed>>
    /\ Commit(s)
    /\ SendTurn(s)
    /\ UNCHANGED steerAfterCommit

\* A prompt submitted while a turn is open, or (OpenFailures) while prompts wait with none open: it goes behind
\* them. One whose line could never be sent (big) is refused at once, never queued (queued_prompt_fits).
QueuePrompt(s, big) ==
    /\ openTurns[s] = 1 \/ (OpenFailures /\ queueLen[s] > 0)
    /\ queueLen[s] < 2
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
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                         cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, fromQueue, steerKept,
                         steerKeptHist, ackAwait, steerLive, openedId, tooLargeKept, noticed>>
            /\ Commit(s)
            /\ UNCHANGED <<sentSeq, steerAfterCommit>>

SpawnChild(s) ==
    /\ driverAlive[s]
    /\ children[s] < 2
    /\ children' = [children EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

FinishChild(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ wakePending' = [wakePending EXCEPT ![s] = IF children'[s] = 0 /\ openTurns[s] = 0 THEN TRUE ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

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
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen,
                 children, hasFallback, wakePending, driverDown, signInHeld, cliActive, cliPrev,
                 cliVerified, cliCanaryOk, cliUpdating>>
    /\ TurnEndsSteers(s)
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

HitQuotaLimit(s) ==
    /\ openTurns[s] = 1
    /\ clock < MaxTime
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = ~hasFallback[s]]
    /\ UNCHANGED quotaZero
    /\ resetAt' = [resetAt EXCEPT ![s] = IF hasFallback[s] THEN 0 ELSE clock + 1]
    /\ wakePending' = [wakePending EXCEPT ![s] = TRUE]
    /\ driverDown' = [driverDown EXCEPT ![s] = ~hasFallback[s]]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen,
                 children, hasFallback, signInHeld, returnOwed, cliActive, cliPrev,
                 cliVerified, cliCanaryOk, cliUpdating>>
    /\ TurnEndsSteers(s)
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

LiftCreditHoldWake(s) ==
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
       ELSE /\ ~IsHeld(s)
            /\ openTurns' = [openTurns EXCEPT ![s] = 1]
            /\ turnsTotal' = turnsTotal + 1
            /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
            /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
            /\ driverDown' = [driverDown EXCEPT ![s] = FALSE]
            /\ creditsOut' = [creditsOut EXCEPT ![s] = FALSE]
            /\ UNCHANGED quotaZero
            /\ resetAt' = [resetAt EXCEPT ![s] = 0]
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

\* The engine's tick for a session out of credits (check_session_credit_reset): once its reset time has passed, or
\* with fallback credits, the hold is lifted and the driver is no longer down; a wake owed opens its turn. Committed
\* (the open's commit, or the session's) before the wake's line is sent.
CreditReset(s) ==
    /\ creditsOut[s]
    /\ hasFallback[s] \/ (resetAt[s] > 0 /\ resetAt[s] <= clock)
    /\ creditsOut' = [creditsOut EXCEPT ![s] = FALSE]
    /\ resetAt' = [resetAt EXCEPT ![s] = 0]
    /\ LET wake == wakePending[s] /\ openTurns[s] = 0 /\ ~signInHeld[s] /\ turnsTotal < MaxTurns IN
       /\ driverDown' = [driverDown EXCEPT ![s] = IF signInHeld[s] THEN @ ELSE FALSE]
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
                             inFlightSteers, steerKept, steerKeptHist, ackAwait, steerLive, sentSeq>>
    /\ UNCHANGED <<clock, crashes, queueLen, children, quotaZero, hasFallback, signInHeld, returnOwed, cliActive,
                 cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait, queuedTotal, fromQueue>>
    /\ UNCHANGED qVars
    /\ Commit(s)
    /\ UNCHANGED steerAfterCommit

MeterUpdate(s, isZero) ==
    /\ driverAlive[s]
    /\ openTurns[s] = 0
    /\ quotaZero' = [quotaZero EXCEPT ![s] = isZero /\ ~hasFallback[s]]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = isZero /\ ~hasFallback[s]]
    /\ driverDown' = [driverDown EXCEPT ![s] = IF ~(isZero /\ ~hasFallback[s]) /\ ~signInHeld[s] THEN FALSE ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 queueLen, children, hasFallback, resetAt, wakePending,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    \* A reading that says the account has credits releases a held session with a commit (clear_account_credits);
    \* one of 0% with no fallback marks the hold in memory only (and in the account's book).
    /\ IF ~(isZero /\ ~hasFallback[s]) /\ creditsOut[s]
       THEN Commit(s) /\ UNCHANGED <<sentSeq, steerAfterCommit>>
       ELSE UNCHANGED storeVars

AdminStart(s) ==
    /\ driverDown[s]
    /\ IF (creditsOut[s] \/ quotaZero[s]) /\ ~hasFallback[s]
       THEN IF Fault = "adminstartzero"
            THEN driverDown' = [driverDown EXCEPT ![s] = FALSE]
            ELSE UNCHANGED driverDown
       ELSE driverDown' = [driverDown EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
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
    /\ UNCHANGED <<clock, turnsTotal, turnSeq, queueLen, creditsOut, quotaZero, hasFallback,
                 resetAt, wakePending, signInHeld, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating>>
    /\ OpenClearsSteers(s)  \* a new adapter: its lists, which the session copies, start empty
    /\ UNCHANGED <<queuedTotal, fromQueue>>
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
          ELSE /\ UNCHANGED <<cliPrev, cliActive>>
       /\ cliUpdating' = FALSE
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

BeginMcpWait(s) ==
    /\ openTurns[s] = 1
    /\ ~mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

PersonSteerPreemptMcp(s) ==
    /\ openTurns[s] = 1
    /\ mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = IF @ = 0 THEN 1 ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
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
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars
    /\ UNCHANGED storeVars

BackToBackSteer(s) ==
    /\ openTurns[s] = 1
    /\ IF Fault = "concurrentsteer"
       THEN inFlightSteers' = [inFlightSteers EXCEPT ![s] = 2]
       ELSE UNCHANGED inFlightSteers
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait>>
    /\ UNCHANGED steerVars
    /\ Commit(s)
    /\ steerAfterCommit' = [steerAfterCommit EXCEPT ![s] = TRUE]
    /\ UNCHANGED sentSeq

\* Done, or an admin start, opens a turn with the queue's oldest prompt (drain_queue_internal).
TakeQueued(s) ==
    /\ openTurns[s] = 0
    /\ queueLen[s] > 0
    /\ turnsTotal < MaxTurns
    /\ ~driverDown[s]
    /\ ~signInHeld[s]
    /\ ~IsHeld(s)
    /\ ~Head(q[s]).big
    /\ q' = [q EXCEPT ![s] = Tail(@)]
    /\ openedId' = [openedId EXCEPT ![s] = Head(q[s]).id]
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
                 wakePending, driverDown, signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, queuedTotal>>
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
       ELSE UNCHANGED <<queueLen, q>>
    /\ UNCHANGED <<nextId, openedId, tooLargeKept, noticed>>
    /\ IF Fault = "openwipessteers"
       THEN steerKept' = [steerKept EXCEPT ![s] = FALSE]
       ELSE UNCHANGED steerKept
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue,
                 steerKeptHist, ackAwait, steerLive>>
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
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue,
                 steerKept, steerKeptHist>>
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
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue>>
    /\ UNCHANGED qVars
    /\ UNCHANGED storeVars

\* The queue's oldest grows over the cap after it was queued: a RETURNED notice owed since goes with it.
HeadGrows(s) ==
    /\ queueLen[s] > 0
    /\ ~Head(q[s]).big
    /\ q' = [q EXCEPT ![s][1].big = TRUE, ![s][1].grown = TRUE]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept,
                 steerKeptHist, ackAwait, steerLive, nextId, openedId, tooLargeKept, noticed>>
    /\ UNCHANGED storeVars

\* The open of a queued prompt whose line is over the cap is refused: it can never be sent, so it leaves the
\* queue with a notice the person sees (drain_queue_internal), and is never tried again.
OpenTooLarge(s) ==
    /\ openTurns[s] = 0
    /\ queueLen[s] > 0
    /\ Head(q[s]).big
    /\ IF Fault = "retrytoolarge"
       THEN /\ tooLargeKept' = [tooLargeKept EXCEPT ![s] = TRUE]
            /\ UNCHANGED <<queueLen, q, noticed>>
       ELSE /\ queueLen' = [queueLen EXCEPT ![s] = @ - 1]
            /\ q' = [q EXCEPT ![s] = Tail(@)]
            /\ noticed' = [noticed EXCEPT ![s] = @ + 1]
            /\ UNCHANGED tooLargeKept
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept,
                 steerKeptHist, ackAwait, steerLive, nextId, openedId>>
    /\ Commit(s)
    /\ UNCHANGED <<sentSeq, steerAfterCommit>>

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
                 steerKept, steerKeptHist>>
    /\ UNCHANGED qVars

Next ==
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
        \/ CompleteTurnOk(s)
        \/ HitQuotaLimit(s)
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
        \/ OpenFailures /\ TakeQueued(s)
        \/ OpenFailures /\ OpenFails(s)
        \/ OpenFailures /\ SteerWrite(s, TRUE)
        \/ OpenFailures /\ SteerWrite(s, FALSE)
        \/ OpenFailures /\ SteerSettled(s)
        \/ OpenFailures /\ HeadGrows(s)
        \/ OpenFailures /\ OpenTooLarge(s)
    \/ storeOk /\ \E ver \in BOOLEAN, can \in BOOLEAN: TryUpdateCli(ver, can)

Spec == Init /\ [][Next]_vars

\* Pure real-state safety invariants (zero shadow fields, zero fault flags):
OneTurn == \A s \in Sessions: openTurns[s] <= 1
NothingSentWhileHeld == \A s \in Sessions: IsHeld(s) => openTurns[s] = 0
\* A stopped driver with no credits stays marked down. The one step that may leave it startable releases its hold: the
\* reset time passed (CreditReset), and the 0% reading of before it stays until the driver's next reading.
NoCredits(s) == (quotaZero[s] \/ creditsOut[s]) /\ ~hasFallback[s] /\ ~driverAlive[s]
AdminStartRespectsZeroQuota ==
    [][\A s \in Sessions: (NoCredits(s) /\ ~driverDown[s])' =>
          \/ NoCredits(s) /\ ~driverDown[s]
          \/ creditsOut[s] /\ ~creditsOut'[s]]_vars
VerifiedCliOnly == cliVerified[cliActive] /\ cliCanaryOk[cliActive]
SteersSerializedFifo == \A s \in Sessions: inFlightSteers[s] <= 1
ReturnCarriedRequiresOwed == \A s \in Sessions: returnCarried[s] => returnOwed[s] > 0
NoChildrenWhenDown == \A s \in Sessions: (~driverAlive[s]) => children[s] = 0
\* PR #1280 review: a failed open loses no queued prompt and no steer record; no phantom steer.
NoQueuedPromptLost == \A s \in Sessions: queuedTotal[s] = fromQueue[s] + queueLen[s] + noticed[s]
QueueMatches == OpenFailures => \A s \in Sessions: Len(q[s]) = queueLen[s]
\* Gap (a): a prompt is queued only if its line fits; one that grows over it after is not kept.
QueuedOnlyIfItFits == \A s \in Sessions: \A i \in 1..Len(q[s]): q[s][i].big => q[s][i].grown
TooLargeNeverKept == \A s \in Sessions: ~tooLargeKept[s]
\* Gap (b): a prompt never opens ahead of one queued before it.
OldestFirst == \A s \in Sessions: \A i \in 1..Len(q[s]): q[s][i].id > openedId[s]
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
