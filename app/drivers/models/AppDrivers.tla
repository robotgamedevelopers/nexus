----------------------------- MODULE AppDrivers -----------------------------
(* Engine Layer A8 formal specification: native C++ multi-harness drivers,
   single-turn coordination, background child tracking, quota/resetAt auto-wake,
   adminStart 0% refusal vs fallback credits, PQ hybrid CLI verification + canary,
   durable cut-turn RETURNED notices, and HEAD^{commit} standing instructions. *)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS
    Sessions,     \* session identifiers
    MaxTurns,     \* max turns opened per trace
    MaxTime,      \* discrete clock horizon
    MaxCrashes,   \* max sudden restarts
    Fault         \* "none" or one of 6 reversed witness bugs

ASSUME Fault \in {"none", "overlappingturns", "wakewhilethrottled", "adminstartzero",
                  "unverifiedcli", "lostturnreturn", "staleinstructions", "cancelonpreempt",
                  "ignorekillsubagent", "concurrentsteer"}
ASSUME MaxTurns >= 1 /\ MaxTime >= 2

VARIABLES
    clock,              \* monotonic server clock (0..MaxTime)
    turnsTotal,         \* total turns opened
    crashes,            \* total crashes / restarts
    driverAlive,        \* [s -> BOOLEAN]: live driver process
    durableLive,        \* [s -> BOOLEAN]: A2 durable driver-started mark (EndedWork)
    openTurns,          \* [s -> 0..2]: count of simultaneously active open turns (must be <= 1)
    turnSeq,            \* [s -> Nat]: last turn seq assigned
    queueLen,           \* [s -> 0..2]: queued human prompts
    children,           \* [s -> 0..2]: background child agents (separate from openTurns)
    creditsOut,         \* [s -> BOOLEAN]: out of credits
    quotaZero,          \* [s -> BOOLEAN]: included quota window hit 0% left
    hasFallback,        \* [s -> BOOLEAN]: fallback credits available (e.g. Antigravity useG1Credits)
    resetAt,            \* [s -> 0..MaxTime]: reset time (0: none)
    wakePending,        \* [s -> BOOLEAN]: automated resetAt wake or bus wake owed
    driverDown,         \* [s -> BOOLEAN]: driver marked down needing recovery/adminStart
    signInHeld,         \* [s -> BOOLEAN]: held for missing login
    returnOwed,         \* [s -> Nat]: unconfirmed cut-turn / ended-work RETURNED notices
    returnCarried,      \* [s -> BOOLEAN]: RETURNED notice sent in current unconfirmed turn
    returnLost,         \* history: a driver cut/crash failed to preserve RETURNED
    sentWhileHeld,      \* history: automated send fired while throttled before resetAt
    badAdminStart,      \* history: adminStart restarted a 0%-quota non-fallback session
    cliActive,          \* 1..2: installed vendor CLI slot
    cliPrev,            \* 1..2: previous kept vendor CLI slot
    cliVerified,        \* [1..2 -> BOOLEAN]: hybrid ML-DSA-65 + Ed25519 + SHA-256 verified
    cliCanaryOk,        \* [1..2 -> BOOLEAN]: --check canary passed
    cliUpdating,        \* BOOLEAN: canary in progress (prev slot kept until canary passes)
    badCliPromoted,     \* history: unsigned / classic-only / failed-canary CLI became active
    committedRev,       \* 1..2: HEAD^{commit} standing instructions revision
    dirtyTree,          \* BOOLEAN: uncommitted edits exist in working tree AGENTS.md
    loadedRev,          \* [s -> 1..2]: committed rev active in session
    loadedFromDirty,    \* history: session loaded uncommitted AGENTS.md instead of HEAD^{commit}
    mcpWait,            \* [s -> BOOLEAN]: turn blocked inside MCP tool call
    cancelOnPreempt,    \* history: live person steer preemption illegally cancelled session/subagents
    staleKilledChild,   \* history: manage_subagents(Action=kill) failed to decrement running children
    concurrentSteer,    \* history: back-to-back steers sent concurrent session/prompt mid-generation
    unackedCrash,       \* [s -> BOOLEAN]: crash/cut occurred and RETURNED not yet confirmed
    expectedChildren,   \* [s -> 0..2]: live children expected from spawn minus finish/kill/crash
    activePrompts       \* [s -> 0..2]: in-flight prompts (concurrent steer pushes this to 2)

vars == <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
          children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
          signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
          cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
          committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer,
          unackedCrash, expectedChildren, activePrompts>>

ZeroMap == [s \in Sessions |-> 0]
FalseMap == [s \in Sessions |-> FALSE]
OneMap == [s \in Sessions |-> 1]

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
    /\ returnLost \in BOOLEAN
    /\ sentWhileHeld \in BOOLEAN
    /\ badAdminStart \in BOOLEAN
    /\ cliActive \in {1, 2}
    /\ cliPrev \in {1, 2}
    /\ cliVerified \in [1..2 -> BOOLEAN]
    /\ cliCanaryOk \in [1..2 -> BOOLEAN]
    /\ cliUpdating \in BOOLEAN
    /\ badCliPromoted \in BOOLEAN
    /\ committedRev \in {1, 2}
    /\ dirtyTree \in BOOLEAN
    /\ loadedRev \in [Sessions -> {1, 2}]
    /\ loadedFromDirty \in BOOLEAN
    /\ mcpWait \in [Sessions -> BOOLEAN]
    /\ cancelOnPreempt \in BOOLEAN
    /\ staleKilledChild \in BOOLEAN
    /\ concurrentSteer \in BOOLEAN
    /\ unackedCrash \in [Sessions -> BOOLEAN]
    /\ expectedChildren \in [Sessions -> 0..2]
    /\ activePrompts \in [Sessions -> 0..2]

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
    /\ returnLost = FALSE
    /\ sentWhileHeld = FALSE
    /\ badAdminStart = FALSE
    /\ cliActive = 1
    /\ cliPrev = 1
    /\ cliVerified = [v \in 1..2 |-> v = 1]
    /\ cliCanaryOk = [v \in 1..2 |-> v = 1]
    /\ cliUpdating = FALSE
    /\ badCliPromoted = FALSE
    /\ committedRev = 1
    /\ dirtyTree = FALSE
    /\ loadedRev = OneMap
    /\ loadedFromDirty = FALSE
    /\ mcpWait = FalseMap
    /\ cancelOnPreempt = FALSE
    /\ staleKilledChild = FALSE
    /\ concurrentSteer = FALSE
    /\ unackedCrash = FalseMap
    /\ expectedChildren = ZeroMap
    /\ activePrompts = ZeroMap

IsHeld(s) == creditsOut[s] /\ resetAt[s] > clock /\ ~hasFallback[s]
QuietAll == \A s \in Sessions: openTurns[s] = 0

\* Advance discrete server time.
Tick ==
    /\ clock < MaxTime
    /\ clock' = clock + 1
    /\ UNCHANGED <<turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>

\* Toggle Antigravity G1 fallback credits (useG1Credits) or quota status.
SetFallback(s, val) ==
    /\ openTurns[s] = 0
    /\ hasFallback' = [hasFallback EXCEPT ![s] = val]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>

\* Toggle dirty working tree AGENTS.md vs committed HEAD^{commit} revision.
EditDirtyTree(s) ==
    /\ ~dirtyTree
    /\ dirtyTree' = TRUE
    /\ IF Fault = "staleinstructions"
       THEN /\ loadedFromDirty' = TRUE
            /\ loadedRev' = [loadedRev EXCEPT ![s] = 2]
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer,
                         unackedCrash, expectedChildren, activePrompts>>
       ELSE /\ loadedRev' = [loadedRev EXCEPT ![s] = committedRev]
            /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                         children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                         signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                         cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                         committedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer,
                         unackedCrash, expectedChildren, activePrompts>>

\* Open a new turn (human prompt or reload): enforces OneTurn & committed-only instructions.
OpenHumanTurn(s) ==
    /\ turnsTotal < MaxTurns
    /\ ~driverDown[s]
    /\ ~signInHeld[s]
    /\ IF Fault = "overlappingturns"
       THEN openTurns[s] < 2
       ELSE openTurns[s] = 0
    /\ turnsTotal' = turnsTotal + 1
    /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
    /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
    /\ openTurns' = [openTurns EXCEPT ![s] = @ + 1]
    /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
    /\ loadedRev' = [loadedRev EXCEPT ![s] = IF Fault = "staleinstructions" /\ dirtyTree THEN 2 ELSE committedRev]
    /\ loadedFromDirty' = IF Fault = "staleinstructions" /\ dirtyTree THEN TRUE ELSE loadedFromDirty
    /\ activePrompts' = [activePrompts EXCEPT ![s] = openTurns'[s]]
    /\ UNCHANGED <<clock, crashes, queueLen, children, creditsOut, quotaZero, hasFallback, resetAt,
                 wakePending, driverDown, signInHeld, returnOwed, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer,
                 unackedCrash, expectedChildren>>

\* Queue a human prompt while a turn is open (never overlapping!).
QueuePrompt(s) ==
    /\ openTurns[s] > 0
    /\ queueLen[s] < 2
    /\ queueLen' = [queueLen EXCEPT ![s] = @ + 1]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>

\* Spawn / complete background child agents (can outlive open turn without holding openTurns!).
SpawnChild(s) ==
    /\ driverAlive[s]
    /\ children[s] < 2
    /\ children' = [children EXCEPT ![s] = @ + 1]
    /\ expectedChildren' = [expectedChildren EXCEPT ![s] = IF @ < 2 THEN @ + 1 ELSE @]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer,
                 unackedCrash, activePrompts>>

FinishChild(s) ==
    /\ children[s] > 0
    /\ children' = [children EXCEPT ![s] = @ - 1]
    /\ expectedChildren' = [expectedChildren EXCEPT ![s] = IF @ > 0 THEN @ - 1 ELSE 0]
    /\ wakePending' = [wakePending EXCEPT ![s] = ((openTurns[s] = 0 /\ children'[s] = 0) \/ @)]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer,
                 unackedCrash, activePrompts>>

\* Turn finishes cleanly: clears carried RETURNED notices (Confirm), drains queue on next turn if needed.
CompleteTurnOk(s) ==
    /\ openTurns[s] = 1
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = FALSE]
    /\ resetAt' = [resetAt EXCEPT ![s] = 0]
    /\ quotaZero' = [quotaZero EXCEPT ![s] = FALSE]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ returnOwed' = [returnOwed EXCEPT ![s] = IF returnCarried[s] THEN 0 ELSE @]
    /\ unackedCrash' = [unackedCrash EXCEPT ![s] = IF returnCarried[s] THEN FALSE ELSE @]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ activePrompts' = [activePrompts EXCEPT ![s] = 0]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen, children,
                 hasFallback, wakePending, driverDown, signInHeld, returnLost, sentWhileHeld,
                 badAdminStart, cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, cancelOnPreempt, staleKilledChild, concurrentSteer,
                 expectedChildren>>

\* Turn hits 0% quota / UsageLimit with optional resetAt ahead.
HitQuotaLimit(s) ==
    /\ openTurns[s] = 1
    /\ clock < MaxTime
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = ~hasFallback[s]]
    /\ quotaZero' = [quotaZero EXCEPT ![s] = TRUE]
    /\ resetAt' = [resetAt EXCEPT ![s] = IF hasFallback[s] THEN 0 ELSE clock + 1]
    /\ wakePending' = [wakePending EXCEPT ![s] = TRUE]
    /\ driverDown' = [driverDown EXCEPT ![s] = ~hasFallback[s]]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ activePrompts' = [activePrompts EXCEPT ![s] = 0]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, turnSeq, queueLen, children,
                 hasFallback, signInHeld, returnOwed, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, cancelOnPreempt, staleKilledChild, concurrentSteer,
                 unackedCrash, expectedChildren>>

\* Automated resetAt wake / LiftCreditHold: MUST wait until clock >= resetAt unless hasFallback.
LiftCreditHoldWake(s) ==
    /\ turnsTotal < MaxTurns
    /\ wakePending[s]
    /\ openTurns[s] = 0
    /\ ~signInHeld[s]
    /\ IF Fault = "wakewhilethrottled"
       THEN TRUE
       ELSE ~IsHeld(s)
    /\ turnsTotal' = turnsTotal + 1
    /\ driverAlive' = [driverAlive EXCEPT ![s] = TRUE]
    /\ durableLive' = [durableLive EXCEPT ![s] = TRUE]
    /\ openTurns' = [openTurns EXCEPT ![s] = 1]
    /\ turnSeq' = [turnSeq EXCEPT ![s] = @ + 1]
    /\ wakePending' = [wakePending EXCEPT ![s] = FALSE]
    /\ creditsOut' = [creditsOut EXCEPT ![s] = FALSE]
    /\ resetAt' = [resetAt EXCEPT ![s] = 0]
    /\ driverDown' = [driverDown EXCEPT ![s] = FALSE]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = (returnOwed[s] > 0)]
    /\ sentWhileHeld' = IF IsHeld(s) THEN TRUE ELSE sentWhileHeld
    /\ activePrompts' = [activePrompts EXCEPT ![s] = 1]
    /\ UNCHANGED <<clock, crashes, queueLen, children, quotaZero, hasFallback, signInHeld,
                 returnOwed, returnLost, badAdminStart, cliActive, cliPrev,
                 cliVerified, cliCanaryOk, cliUpdating, badCliPromoted, committedRev, dirtyTree,
                 loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer,
                 unackedCrash, expectedChildren>>

\* AdminStart: may mend a down driver ONLY if ~quotaZero \/ hasFallback (0% refusal otherwise).
AdminStart(s) ==
    /\ driverDown[s]
    /\ ~signInHeld[s]
    /\ IF Fault = "adminstartzero"
       THEN TRUE
       ELSE (~quotaZero[s] \/ hasFallback[s]) /\ ~creditsOut[s]
    /\ driverDown' = [driverDown EXCEPT ![s] = FALSE]
    /\ badAdminStart' = IF (quotaZero[s] /\ ~hasFallback[s]) THEN TRUE ELSE badAdminStart
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, signInHeld,
                 returnOwed, returnCarried, returnLost, sentWhileHeld, cliActive, cliPrev,
                 cliVerified, cliCanaryOk, cliUpdating, badCliPromoted, committedRev, dirtyTree,
                 loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>

\* Sudden driver crash / cut turn / server restart while live or open turn -> must record RETURNED!
CrashOrCutDriver(s) ==
    /\ crashes < MaxCrashes
    /\ durableLive[s]
    /\ crashes' = crashes + 1
    /\ driverAlive' = [driverAlive EXCEPT ![s] = FALSE]
    /\ durableLive' = [durableLive EXCEPT ![s] = FALSE]
    /\ openTurns' = [openTurns EXCEPT ![s] = 0]
    /\ children' = [children EXCEPT ![s] = 0]
    /\ expectedChildren' = [expectedChildren EXCEPT ![s] = 0]
    /\ activePrompts' = [activePrompts EXCEPT ![s] = 0]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ returnCarried' = [returnCarried EXCEPT ![s] = FALSE]
    /\ unackedCrash' = [unackedCrash EXCEPT ![s] = TRUE]
    /\ IF Fault = "lostturnreturn"
       THEN /\ returnLost' = TRUE
            /\ returnOwed' = [returnOwed EXCEPT ![s] = 0]
       ELSE /\ returnLost' = returnLost
            /\ returnOwed' = [returnOwed EXCEPT ![s] = IF (openTurns[s] > 0 \/ @ = 0) /\ @ < MaxTurns + MaxCrashes + 2 THEN @ + 1 ELSE @]
    /\ driverDown' = [driverDown EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<clock, turnsTotal, turnSeq, queueLen, creditsOut, quotaZero, hasFallback, resetAt, wakePending,
                 signInHeld, sentWhileHeld, badAdminStart, cliActive, cliPrev, cliVerified,
                 cliCanaryOk, cliUpdating, badCliPromoted, committedRev, dirtyTree, loadedRev,
                 loadedFromDirty, cancelOnPreempt, staleKilledChild, concurrentSteer>>

\* Vendor CLI auto-update: verify hybrid ML-DSA + Ed25519 + SHA-256, stage, wait for QuietAll, canary.
TryUpdateCli(verified, canaryOk) ==
    /\ ~cliUpdating
    /\ cliActive = 1
    /\ QuietAll
    /\ IF Fault = "unverifiedcli"
       THEN /\ cliActive' = 2
            /\ cliPrev' = 1
            /\ cliVerified' = [cliVerified EXCEPT ![2] = verified]
            /\ cliCanaryOk' = [cliCanaryOk EXCEPT ![2] = canaryOk]
            /\ badCliPromoted' = (~verified \/ ~canaryOk)
            /\ UNCHANGED <<cliUpdating>>
       ELSE /\ verified \* Refuse unsigned / classic-only / hash-mismatched before relink!
            /\ cliVerified' = [cliVerified EXCEPT ![2] = TRUE]
            /\ cliCanaryOk' = [cliCanaryOk EXCEPT ![2] = canaryOk]
            /\ IF canaryOk
               THEN /\ cliPrev' = 1
                    /\ cliActive' = 2
                    /\ cliUpdating' = FALSE
                    /\ badCliPromoted' = badCliPromoted
               ELSE \* Failed canary rolls back immediately to kept slot 1!
                    /\ cliPrev' = 1
                    /\ cliActive' = 1
                    /\ cliUpdating' = FALSE
                    /\ badCliPromoted' = badCliPromoted
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>


BeginMcpWait(s) ==
    /\ openTurns[s] = 1
    /\ ~mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, cancelOnPreempt, staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>

PersonSteerPreemptMcp(s) ==
    /\ openTurns[s] = 1
    /\ mcpWait[s]
    /\ mcpWait' = [mcpWait EXCEPT ![s] = FALSE]
    /\ IF Fault = "cancelonpreempt"
       THEN /\ cancelOnPreempt' = TRUE
            /\ children' = [children EXCEPT ![s] = 0]
       ELSE /\ cancelOnPreempt' = cancelOnPreempt
            /\ UNCHANGED children
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, staleKilledChild, concurrentSteer, unackedCrash, expectedChildren, activePrompts>>

KillChild(s) ==
    /\ driverAlive[s]
    /\ children[s] > 0
    /\ expectedChildren' = [expectedChildren EXCEPT ![s] = IF @ > 0 THEN @ - 1 ELSE 0]
    /\ IF Fault = "ignorekillsubagent"
       THEN /\ staleKilledChild' = TRUE
            /\ UNCHANGED <<children, wakePending>>
       ELSE /\ staleKilledChild' = staleKilledChild
            /\ children' = [children EXCEPT ![s] = @ - 1]
            /\ UNCHANGED wakePending
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 creditsOut, quotaZero, hasFallback, resetAt, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, concurrentSteer,
                 unackedCrash, activePrompts>>

BackToBackSteer(s) ==
    /\ openTurns[s] = 1
    /\ IF Fault = "concurrentsteer"
       THEN /\ concurrentSteer' = TRUE
            /\ activePrompts' = [activePrompts EXCEPT ![s] = 2]
       ELSE /\ concurrentSteer' = concurrentSteer
            /\ UNCHANGED activePrompts
    /\ UNCHANGED <<clock, turnsTotal, crashes, driverAlive, durableLive, openTurns, turnSeq, queueLen,
                 children, creditsOut, quotaZero, hasFallback, resetAt, wakePending, driverDown,
                 signInHeld, returnOwed, returnCarried, returnLost, sentWhileHeld, badAdminStart,
                 cliActive, cliPrev, cliVerified, cliCanaryOk, cliUpdating, badCliPromoted,
                 committedRev, dirtyTree, loadedRev, loadedFromDirty, mcpWait, cancelOnPreempt, staleKilledChild,
                 unackedCrash, expectedChildren>>

Next ==
    \/ Tick
    \/ \E s \in Sessions:
        \/ SetFallback(s, TRUE)
        \/ SetFallback(s, FALSE)
        \/ EditDirtyTree(s)
        \/ OpenHumanTurn(s)
        \/ QueuePrompt(s)
        \/ SpawnChild(s)
        \/ FinishChild(s)
        \/ CompleteTurnOk(s)
        \/ HitQuotaLimit(s)
        \/ LiftCreditHoldWake(s)
        \/ AdminStart(s)
        \/ CrashOrCutDriver(s)
        \/ BeginMcpWait(s)
        \/ PersonSteerPreemptMcp(s)
        \/ KillChild(s)
        \/ BackToBackSteer(s)
    \/ \E ver \in BOOLEAN, can \in BOOLEAN: TryUpdateCli(ver, can)

Spec == Init /\ [][Next]_vars

\* Core safety invariants (real state properties paired with fault-witness checks):
OneTurn == \A s \in Sessions: openTurns[s] <= 1
NothingSentWhileHeld == (~sentWhileHeld) /\ (\A s \in Sessions: IsHeld(s) => openTurns[s] = 0)
AdminStartRespectsZeroQuota == (~badAdminStart) /\ (\A s \in Sessions: (creditsOut[s] /\ quotaZero[s] /\ ~hasFallback[s]) => driverDown[s])
VerifiedCliOnly == (~badCliPromoted) /\ cliVerified[cliActive] /\ cliCanaryOk[cliActive]
NoLostTurnReturn == (~returnLost) /\ (\A s \in Sessions: unackedCrash[s] => returnOwed[s] > 0)
InstructionsCommittedOnly == (~loadedFromDirty) /\ (\A s \in Sessions: loadedRev[s] <= committedRev)
NoCancelOnPersonPreempt == (~cancelOnPreempt) /\ (\A s \in Sessions: children[s] >= expectedChildren[s])
KilledSubagentsCleared == (~staleKilledChild) /\ (\A s \in Sessions: children[s] <= expectedChildren[s] /\ (~driverAlive[s] => children[s] = 0))
SteersSerializedFifo == (~concurrentSteer) /\ (\A s \in Sessions: activePrompts[s] <= 1)
=============================================================================
