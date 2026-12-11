----------------------------- MODULE AppDrivers -----------------------------
(* Engine Layer A8 formal specification: native C++ multi-harness drivers,
   single-turn coordination, background child tracking, quota/resetAt auto-wake,
   adminStart 0% refusal vs fallback credits, PQ hybrid CLI verification + canary,
   durable cut-turn RETURNED notices, and FIFO steer serialization.
   Every variable and invariant is strictly over real production fields on
   SessionSnapshot / HarnessUpdater (zero shadow fields, zero fault flags). *)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS
    Sessions,     \* session identifiers
    MaxTurns,     \* max turns opened per trace
    MaxTime,      \* discrete clock horizon
    MaxCrashes,   \* max sudden restarts
    Fault         \* "none" or one of 5 reversed witness bugs

ASSUME Fault \in {"none", "overlappingturns", "wakewhilethrottled", "adminstartzero",
                  "unverifiedcli", "concurrentsteer"}
ASSUME MaxTurns >= 1 /\ MaxTime >= 2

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
    inFlightSteers      \* [s -> 0..2]: in-flight steers on open turn (SessionSnapshot::in_flight_steers.size())

vars == <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
          children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
          signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified, cliCanaryOk,
          cliUpdating, mcpWait, inFlightSteers>>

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

IsHeld(s) == creditsOut[s] /\ resetAt[s] > clock /\ ~hasFallback[s]
QuietAll == \A s \in Sessions: openTurns[s] = 0

Tick ==
    /\ clock < MaxTime
    /\ clock' = clock + 1
    /\ UNCHANGED <<turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>

SetFallback(s, val) ==
    /\ openTurns[s] = 0
    /\ hasFallback' = [hasFallback EXCEPT ![s] = val]
    /\ quotaZero' = [quotaZero EXCEPT ![s] = IF val THEN FALSE ELSE @]
    /\ driverDown' = [driverDown EXCEPT ![s] = IF (~val /\ (quotaZero[s] \/ creditsOut[s]) /\ ~driverAlive[s]) THEN TRUE ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, resetAt, wakePending,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>

OpenHumanTurn(s) ==
    /\ turnsTotal < MaxTurns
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

QueuePrompt(s) ==
    /\ openTurns[s] = 1
    /\ queueLen[s] < 2
    /\ queueLen' = [queueLen EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>

SpawnChild(s) ==
    /\ driverAlive[s]
    /\ children[s] < 2
    /\ children' = [children EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>

FinishChild(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ wakePending' = [wakePending EXCEPT ![s] = IF children'[s] = 0 /\ openTurns[s] = 0 THEN TRUE ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>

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

BeginMcpWait(s) ==
    /\ openTurns[s] = 1
    /\ ~mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, inFlightSteers>>

PersonSteerPreemptMcp(s) ==
    /\ openTurns[s] = 1
    /\ mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ inFlightSteers' = [inFlightSteers EXCEPT ![s] = IF @ = 0 THEN 1 ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating>>

KillChild(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait, inFlightSteers>>

BackToBackSteer(s) ==
    /\ openTurns[s] = 1
    /\ IF Fault = "concurrentsteer"
       THEN inFlightSteers' = [inFlightSteers EXCEPT ![s] = 2]
       ELSE UNCHANGED inFlightSteers
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, mcpWait>>

Next ==
    \/ Tick
    \/ \E s \in Sessions:
        \/ SetFallback(s, TRUE)
        \/ SetFallback(s, FALSE)
        \/ OpenHumanTurn(s)
        \/ QueuePrompt(s)
        \/ SpawnChild(s)
        \/ FinishChild(s)
        \/ CompleteTurnOk(s)
        \/ HitQuotaLimit(s)
        \/ MeterUpdate(s, TRUE)
        \/ MeterUpdate(s, FALSE)
        \/ LiftCreditHoldWake(s)
        \/ AdminStart(s)
        \/ CrashOrCutDriver(s)
        \/ BeginMcpWait(s)
        \/ PersonSteerPreemptMcp(s)
        \/ KillChild(s)
        \/ BackToBackSteer(s)
    \/ \E ver \in BOOLEAN, can \in BOOLEAN: TryUpdateCli(ver, can)

Spec == Init /\ [][Next]_vars

\* Pure real-state safety invariants (zero shadow fields, zero fault flags):
OneTurn == \A s \in Sessions: openTurns[s] <= 1
NothingSentWhileHeld == \A s \in Sessions: IsHeld(s) => openTurns[s] = 0
AdminStartRespectsZeroQuota == \A s \in Sessions: ((quotaZero[s] \/ creditsOut[s]) /\ ~hasFallback[s] /\ ~driverAlive[s]) => driverDown[s]
VerifiedCliOnly == cliVerified[cliActive] /\ cliCanaryOk[cliActive]
SteersSerializedFifo == \A s \in Sessions: inFlightSteers[s] <= 1
ReturnCarriedRequiresOwed == \A s \in Sessions: returnCarried[s] => returnOwed[s] > 0
NoChildrenWhenDown == \A s \in Sessions: (~driverAlive[s]) => children[s] = 0
=============================================================================
