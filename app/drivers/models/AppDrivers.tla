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
   awaits an ack for (PR #1280 review). *)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS
    Sessions,     \* session identifiers
    MaxTurns,     \* max turns opened per trace
    MaxTime,      \* discrete clock horizon
    MaxCrashes,   \* max sudden restarts
    Fault,        \* "none" or one of 11 reversed witness bugs
    OpenFailures  \* BOOLEAN: take TakeQueued, OpenFails, SteerWrite and SteerSettled (their own configuration,
                  \* AppDriversOpenFailures.cfg, at smaller turn, clock and crash bounds, keeps each check under its cap)

ASSUME Fault \in {"none", "overlappingturns", "wakewhilethrottled", "adminstartzero",
                  "unverifiedcli", "concurrentsteer", "losequeued", "openwipessteers", "phantomsteer",
                  "noencodedcheck", "retrytoolarge", "submitskips", "queuewake", "wakeonstopped",
                  "wakesignedout", "peersteerwhileheld"}
ASSUME MaxTurns >= 1 /\ MaxTime >= 1
ASSUME OpenFailures \in BOOLEAN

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
    peerSteered         \* [s -> BOOLEAN]: history: another AI's message was steered into the open turn since it opened
                        \* (steer_open_turn with person false answered ok)

vars == <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
          children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
          signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified, cliCanaryOk,
          cliUpdating, mcpWait, inFlightSteers, queuedTotal, fromQueue, steerKept, steerKeptHist,
          ackAwait, steerLive, q, nextId, openedId, tooLargeKept, noticed, stopped, wakesQueued,
          openWake, peerSteered>>

\* The stop and the driver's wake (row 2.7): only PersonStop, DriverWake and the person's open change them, so every
\* action that leaves the queue's or the steers' records alone leaves them alone too.
wakeVars == <<stopped, wakesQueued>>
qVars == <<q, nextId, openedId, tooLargeKept, noticed, wakeVars>>
steerVars == <<queuedTotal, fromQueue, steerKept, steerKeptHist, ackAwait, steerLive, q, nextId, openedId,
               tooLargeKept, noticed, wakeVars, peerSteered>>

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

\* Held (v1.0.80 src/server/credits.h:86-112): out of credits with a reset time ahead. Nothing but the person's own
\* prompt goes to the account then; with no reset time (resetAt = 0) nothing is held. Fallback credits play no part:
\* v1 reads them only for the admin start's 0% check (src/sync/hub.cpp:5490-5506).
IsHeld(s) == creditsOut[s] /\ resetAt[s] > clock
QuietAll == \A s \in Sessions: openTurns[s] = 0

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

SetFallback(s, val) ==
    /\ openTurns[s] = 0
    /\ hasFallback' = [hasFallback EXCEPT ![s] = val]
    /\ quotaZero' = [quotaZero EXCEPT ![s] = IF val THEN FALSE ELSE @]
    /\ driverDown' = [driverDown EXCEPT ![s] = IF (~val /\ (quotaZero[s] \/ creditsOut[s]) /\ ~driverAlive[s]) THEN TRUE ELSE @]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, resetAt, wakePending,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>
    /\ UNCHANGED steerVars

\* The person's own prompt: never held or refused for credits or a 0% window, held or not, fallback or not; it is
\* the check, and it lifts nothing (v1 supervisor.cpp:867 and 927-932). Only a sign-in hold refuses it.
\* It takes the owed wake with it: the limit's "go on" goes no more (v1 supervisor.cpp:933-938, 2441-2444).
OpenHumanTurn(s) ==
    /\ openWake' = [openWake EXCEPT ![s] = FALSE]
    /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
    /\ turnsTotal < MaxTurns
    /\ OpenFailures => (queueLen[s] = 0 \/ Fault = "submitskips")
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
    /\ openedId' = IF OpenFailures THEN [openedId EXCEPT ![s] = nextId[s]] ELSE openedId
    /\ nextId' = IF OpenFailures THEN [nextId EXCEPT ![s] = @ + 1] ELSE nextId
    /\ UNCHANGED <<q, tooLargeKept, noticed>>
    \* The person's prompt ends the stop and goes first (submit_prompt, stop_rule.h).
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ UNCHANGED wakesQueued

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
            /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                         cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, fromQueue, steerKept,
                         steerKeptHist, ackAwait, steerLive, openedId, tooLargeKept, noticed, peerSteered,
                         wakeVars>>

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

\* The last child ending with no turn open is the driver's wake (v1 src/server/supervisor.cpp:1475-1498, wakeable
\* :1933-1939; DriverSessionManager::take_driver_wake): dropped while prompts wait or the account is signed out (the
\* driver gives the next turn what it held); kept through a credits hold (wakePending, held_wake); dropped with the
\* driver down; otherwise it opens a wake turn in the same step. The faulty walk strandchildwake (only wakePending, no
\* turn: v2 before this row, audit F-H9) is refused by the trace's Matches.
FinishChild(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ LET wake  == children[s] = 1 /\ openTurns[s] = 0
           drop  == queueLen[s] > 0 \/ signInHeld[s] \/ (stopped[s] /\ Fault # "wakeonstopped")
           kept  == wake /\ ~drop /\ IsHeld(s)
           opens == wake /\ ~drop /\ ~IsHeld(s) /\ ~driverDown[s]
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
             ELSE /\ UNCHANGED <<turnsTotal, openTurns, turnSeq, durableLive, returnCarried, inFlightSteers>>
                  /\ UNCHANGED steerVars
    /\ AnsweredIf(s, openTurns[s] = 1 /\ children'[s] > 0)
    /\ UNCHANGED <<clock, crashes, driverAlive, queueLen,
                 quotaZero, hasFallback, driverDown,
                 signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait>>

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

\* The open turn's usage limit, with a reset time ahead (timed) or none: out of credits, fallback credits or not. A
\* report with no time keeps the time already known (v1 Credits::limitReported, ResetKept). With the reset ahead the
\* start is held (driverDown, v1 held_) and the limit's own wake is owed for the reset; with none nothing is held and
\* no wake is owed that no reset would send (v1 Supervisor::rotationExhausted, supervisor.cpp:549-552).
HitQuotaLimit(s, timed) ==
    /\ openTurns[s] = 1
    /\ clock < MaxTime
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = TRUE]
    /\ UNCHANGED quotaZero
    /\ resetAt' = [resetAt EXCEPT ![s] = IF timed THEN clock + 1 ELSE @]
    /\ wakePending' = [wakePending EXCEPT ![s] = IF resetAt'[s] > clock THEN TRUE ELSE @]
    /\ driverDown' = [driverDown EXCEPT ![s] = IF resetAt'[s] > clock THEN TRUE ELSE @]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
    /\ UNCHANGED <<openWake, clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen,
                 children, hasFallback, signInHeld, returnOwed, cliActive, cliPrev,
                 cliVerified, cliCanaryOk, cliUpdating>>
    /\ TurnEndsSteers(s)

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
       ELSE /\ ~IsHeld(s)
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
                 driverDown, signInHeld, returnOwed, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, queuedTotal>>
    /\ UNCHANGED wakeVars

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

\* The person's stop with no turn open and nothing queued (blank_slate; a stop mid-turn, and the queue it drops, are
\* AppRestart.tla's): stopped, and a held wake dropped.
PersonStop(s) ==
    /\ openTurns[s] = 0
    /\ queueLen[s] = 0
    /\ ~stopped[s]
    /\ stopped' = [stopped EXCEPT ![s] = TRUE]
    /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers, wakesQueued>>
    /\ UNCHANGED <<queuedTotal, fromQueue, steerKept, steerKeptHist, ackAwait, steerLive, openWake, peerSteered>>
    /\ UNCHANGED <<q, nextId, openedId, tooLargeKept, noticed>>

\* The harness's own wake (proto::Wake; take_driver_wake), as v1's Supervisor takes it (supervisor.cpp:1475-1498):
\* dropped when it crosses a turn or prompts wait, or the AI is stopped or signed out, or its driver is down; kept
\* through a credits hold; else it opens a wake turn. Witnesses: queuewake (queued behind the open turn, v2 before row
\* 2.7) is refused by WakeNeverQueued; wakeonstopped (opened on a stopped AI, audit F-M2) by StoppedOpensNothing.
DriverWake(s) ==
    /\ driverAlive[s]
    /\ LET drop   == openTurns[s] = 1 \/ queueLen[s] > 0 \/ signInHeld[s] \/ (stopped[s] /\ Fault # "wakeonstopped")
           kept   == ~drop /\ IsHeld(s)
           opens  == ~drop /\ ~IsHeld(s) /\ ~driverDown[s]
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
             ELSE /\ UNCHANGED <<turnsTotal, openTurns, turnSeq, durableLive, returnCarried, inFlightSteers>>
                  /\ UNCHANGED <<steerKept, steerKeptHist, ackAwait, steerLive, peerSteered>>
    /\ UNCHANGED <<clock, crashes, driverAlive, queueLen, children, creditsOut, quotaZero, hasFallback, resetAt,
                 driverDown, signInHeld, returnOwed, cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait,
                 stopped>>
    /\ UNCHANGED <<queuedTotal, fromQueue>>
    /\ UNCHANGED <<q, nextId, openedId, tooLargeKept, noticed>>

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

\* The person signs in (resume_after_sign_in): the hold lifts and the driver is up unless the credits hold it; with
\* nothing queued, a wake pending from a usage limit opens its turn (row 2.8's), never a driver's wake (dropped on
\* arrival, DriverWake).
SignIn(s) ==
    /\ signInHeld[s]
    /\ queueLen[s] = 0
    /\ signInHeld' = [signInHeld EXCEPT ![s] = FALSE]
    /\ LET up    == ~(IsHeld(s) \/ creditsOut[s])
           opens == up /\ openTurns[s] = 0 /\ ~stopped[s] /\ wakePending[s] /\ turnsTotal < MaxTurns
       IN /\ driverDown' = [driverDown EXCEPT ![s] = IF up THEN FALSE ELSE @]
          /\ openWake' = [openWake EXCEPT ![s] = opens \/ @]
          /\ IF opens
             THEN /\ turnsTotal' = turnsTotal + 1
                  /\ openTurns' = [openTurns EXCEPT ![s] = 1]
                  /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
                  /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
                  /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
                  /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
                  /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = 0]
                  /\ OpenClearsSteers(s)
             ELSE /\ UNCHANGED <<turnsTotal, openTurns, turnSeq, wakePending, durableLive, returnCarried,
                                 inFlightSteers>>
                  /\ UNCHANGED <<steerKept, steerKeptHist, ackAwait, steerLive, peerSteered>>
    /\ UNCHANGED <<clock, crashes, driverAlive, queueLen, children, creditsOut, quotaZero, hasFallback, resetAt,
                 returnOwed, cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, mcpWait>>
    /\ UNCHANGED <<queuedTotal, fromQueue>>
    /\ UNCHANGED qVars

Next ==
    \/ Tick
    \/ \E s \in Sessions:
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
    \/ \E ver \in BOOLEAN, can \in BOOLEAN: TryUpdateCli(ver, can)

Spec == Init /\ [][Next]_vars

\* Pure real-state safety invariants (zero shadow fields, zero fault flags):
OneTurn == \A s \in Sessions: openTurns[s] <= 1
\* While held nothing but the person's own prompt goes: no wake turn is open while the account is held, and no other
\* AI's message has been steered into the turn that is open.
NothingSentWhileHeld == \A s \in Sessions: (IsHeld(s) /\ openTurns[s] = 1) => (~openWake[s] /\ ~peerSteered[s])
AdminStartRespectsZeroQuota == \A s \in Sessions:
    ((creditsOut[s] \/ (quotaZero[s] /\ ~hasFallback[s])) /\ ~driverAlive[s]) => driverDown[s]
VerifiedCliOnly == cliVerified[cliActive] /\ cliCanaryOk[cliActive]
SteersSerializedFifo == \A s \in Sessions: inFlightSteers[s] <= 1
ReturnCarriedRequiresOwed == \A s \in Sessions: returnCarried[s] => returnOwed[s] > 0
NoChildrenWhenDown == \A s \in Sessions: (~driverAlive[s]) => children[s] = 0
\* Row 2.7: a driver's wake is never queued (v1 drops one that crosses a send); only the person opens a turn of a
\* stopped AI, and a stop drops a held wake; nothing opens a turn of an AI signed out.
WakeNeverQueued == \A s \in Sessions: wakesQueued[s] = 0
StoppedOpensNothing == \A s \in Sessions: stopped[s] => openTurns[s] = 0 /\ ~wakePending[s]
SignedOutOpensNothing == \A s \in Sessions: signInHeld[s] => openTurns[s] = 0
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
=============================================================================
