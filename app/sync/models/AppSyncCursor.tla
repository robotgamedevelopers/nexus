--------------------------- MODULE AppSyncCursor ---------------------------
(* Formal specification of Nexus session activity & state cursor (R032, R033, R103, R239).
   Models all five waiting/pending classes that must keep the cursor pulsing blue
   (Activity Busy/Working -> CursorLook "pulse") and never fall back to "grey" (Idle),
   including across server restarts/handovers, link drops, broken states, and credits exhaustion:
     1. openTurn / starting / runnable recoveryOwed / harnessBusy / childAgents > 0
     2. queued prompts, saved continuations, deliverable wakeable bus messages
     3. scheduled self-wake (wakeSession) or active retry wake (wakeRetry), eagerly loaded at startup
     4. unreleased nexus_own declaration targeting this session (declare/release + restart durable)
     5. running/uncollected nexus_ssh job or active /goal loop
   Bug = "none" passes all invariants; 6 reversed witnesses fail their targeted invariant. *)
EXTENDS Integers

CONSTANTS
    MaxRestarts,
    Bug  \* "none" | "lazy_notes" | "drop_self_wake" | "drop_wake_retry" | "drop_own" | "drop_ssh" | "drop_goal" | "passive_out_blue"

VARIABLES
    openTurn,
    starting,
    recoveryOwed,
    harnessBusy,
    childAgents,     \* 0..1 (any active background children/programs)
    qPrompt,
    qCont,
    qBus,
    secOpen,         \* whether a secondary session is open (for wakeSession fallback)
    selfWake,        \* "none" | "primary" | "secondary"
    wakeRetry,
    ownHeld,         \* "none" | "primary" | "secondary"
    sshState,        \* "none" | "running" | "uncollected"
    goalActive,
    notesLoaded,
    broken,
    creditsOut,
    link,            \* "live" | "lost"
    restarts,
    srvAct,          \* "idle" | "busy" | "working" | "down"
    winLook          \* "grey" | "pulse" | "red" | "outline" | "none"

vars == <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus,
          secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded,
          broken, creditsOut, link, restarts, srvAct, winLook>>

SelfWakeTargetsPrimary == selfWake = "primary" \/ (selfWake = "secondary" /\ ~secOpen)
OwnTargetsPrimary == ownHeld = "primary" \/ (ownHeld = "secondary" /\ ~secOpen)

ActiveTrying ==
    \/ openTurn \/ harnessBusy \/ childAgents > 0
    \/ (~broken /\ (starting \/ (recoveryOwed /\ ~creditsOut) \/ qPrompt \/ qCont \/ qBus))

PendingWaitActive ==
    \/ openTurn \/ starting \/ (recoveryOwed /\ ~creditsOut) \/ harnessBusy \/ childAgents > 0
    \/ qPrompt \/ qCont \/ qBus
    \/ SelfWakeTargetsPrimary \/ wakeRetry \/ OwnTargetsPrimary
    \/ sshState # "none" \/ goalActive

ComputeSrvAct(ot, st, ro, hb, ca, qp, qc, qb, swp, wr, ownp, ss, ga, nl, br, co) ==
    IF ot \/ hb THEN "busy"
    ELSE IF ca > 0 THEN "working"
    ELSE IF br THEN "down"
    ELSE IF st \/ (ro /\ ~co) \/ qp \/ qc \/ qb THEN "busy"
    ELSE IF (~co \/ Bug = "passive_out_blue") /\
            (  (nl /\ swp /\ Bug # "drop_self_wake")
            \/ (nl /\ wr /\ Bug # "drop_wake_retry")
            \/ (nl /\ ownp /\ Bug # "drop_own")
            \/ (ss # "none" /\ Bug # "drop_ssh")
            \/ (ga /\ Bug # "drop_goal")) THEN "working"
    ELSE "idle"

ComputeWinLook(act, cr, lk) ==
    IF lk = "lost" THEN "outline"
    ELSE IF act = "down" THEN "red"
    ELSE IF act \in {"busy", "working"} THEN "pulse"
    ELSE IF cr THEN "none"
    ELSE "grey"

SyncViews ==
    /\ srvAct' = ComputeSrvAct(openTurn', starting', recoveryOwed', harnessBusy', childAgents',
                               qPrompt', qCont', qBus',
                               (selfWake' = "primary" \/ (selfWake' = "secondary" /\ ~secOpen')),
                               wakeRetry',
                               (ownHeld' = "primary" \/ (ownHeld' = "secondary" /\ ~secOpen')),
                               sshState', goalActive', notesLoaded', broken', creditsOut')
    /\ winLook' = ComputeWinLook(srvAct', creditsOut', link')

TypeOK ==
    /\ openTurn \in BOOLEAN /\ starting \in BOOLEAN /\ recoveryOwed \in BOOLEAN /\ harnessBusy \in BOOLEAN
    /\ childAgents \in 0..1
    /\ qPrompt \in BOOLEAN /\ qCont \in BOOLEAN /\ qBus \in BOOLEAN
    /\ secOpen \in BOOLEAN
    /\ selfWake \in {"none", "primary", "secondary"} /\ wakeRetry \in BOOLEAN
    /\ ownHeld \in {"none", "primary", "secondary"} /\ sshState \in {"none", "running", "uncollected"}
    /\ goalActive \in BOOLEAN /\ notesLoaded \in BOOLEAN
    /\ broken \in BOOLEAN /\ creditsOut \in BOOLEAN
    /\ link \in {"live", "lost"}
    /\ restarts \in 0..MaxRestarts
    /\ srvAct \in {"idle", "busy", "working", "down"}
    /\ winLook \in {"grey", "pulse", "red", "outline", "none"}

Init ==
    /\ openTurn = FALSE /\ starting = FALSE /\ recoveryOwed = FALSE /\ harnessBusy = FALSE
    /\ childAgents = 0
    /\ qPrompt = FALSE /\ qCont = FALSE /\ qBus = FALSE
    /\ secOpen = TRUE
    /\ selfWake = "none" /\ wakeRetry = FALSE /\ ownHeld = "none"
    /\ sshState = "none" /\ goalActive = FALSE /\ notesLoaded = TRUE
    /\ broken = FALSE /\ creditsOut = FALSE /\ link = "live" /\ restarts = 0
    /\ srvAct = "idle" /\ winLook = "grey"

ToggleOpen == /\ openTurn' = ~openTurn /\ UNCHANGED <<starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleStart == /\ starting' = ~starting /\ UNCHANGED <<openTurn, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleRec == /\ recoveryOwed' = ~recoveryOwed /\ UNCHANGED <<openTurn, starting, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleHBusy == /\ harnessBusy' = ~harnessBusy /\ UNCHANGED <<openTurn, starting, recoveryOwed, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleChild == /\ childAgents' = 1 - childAgents /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleQPrompt == /\ qPrompt' = ~qPrompt /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleQCont == /\ qCont' = ~qCont /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleQBus == /\ qBus' = ~qBus /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleSec == /\ secOpen' = ~secOpen /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>

StepSelfWake == /\ selfWake' \in ({"none", "primary", "secondary"} \ {selfWake}) /\ notesLoaded' = TRUE /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, wakeRetry, ownHeld, sshState, goalActive, broken, creditsOut, link, restarts>>
ToggleRetry == /\ wakeRetry' = ~wakeRetry /\ notesLoaded' = TRUE /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, ownHeld, sshState, goalActive, broken, creditsOut, link, restarts>>
StepOwn == /\ ownHeld' \in ({"none", "primary", "secondary"} \ {ownHeld}) /\ notesLoaded' = TRUE /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, sshState, goalActive, broken, creditsOut, link, restarts>>
StepSsh == /\ sshState' \in ({"none", "running", "uncollected"} \ {sshState}) /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleGoal == /\ goalActive' = ~goalActive /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, notesLoaded, broken, creditsOut, link, restarts>>

ToggleBroken == /\ broken' = ~broken /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, creditsOut, link, restarts>>
ToggleCredits == /\ creditsOut' = ~creditsOut /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, link, restarts>>
ToggleLink == /\ link' = (IF link = "live" THEN "lost" ELSE "live") /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, restarts>>

ServerRestart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ openTurn' = FALSE
    /\ starting' = FALSE
    /\ harnessBusy' = FALSE
    /\ childAgents' = 0
    /\ notesLoaded' = (Bug # "lazy_notes")
    /\ UNCHANGED <<recoveryOwed, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, broken, creditsOut, link>>

Next ==
    /\ (ToggleOpen \/ ToggleStart \/ ToggleRec \/ ToggleHBusy \/ ToggleChild
        \/ ToggleQPrompt \/ ToggleQCont \/ ToggleQBus \/ ToggleSec
        \/ StepSelfWake \/ ToggleRetry \/ StepOwn \/ StepSsh \/ ToggleGoal
        \/ ToggleBroken \/ ToggleCredits \/ ToggleLink \/ ServerRestart)
    /\ SyncViews

Spec == Init /\ [][Next]_vars

\* Grey literally means stopped and waiting on nothing (R032, R239).
GreyMeansStopped ==
    (winLook = "grey") => (~PendingWaitActive /\ ~broken /\ ~creditsOut /\ link = "live")

\* Every pending wait keeps pulsing blue unless broken/credits/lost (R239).
WaitingNeverGrey ==
    (PendingWaitActive /\ ~broken /\ ~creditsOut /\ link = "live") =>
        (winLook = "pulse" /\ srvAct \in {"busy", "working"})

BrokenRedWhenNotRunning ==
    (broken /\ ~openTurn /\ ~harnessBusy /\ childAgents = 0 /\ link = "live") => (winLook = "red")

LostAlwaysOutline ==
    (link = "lost") => (winLook = "outline")

TryingIsBlue ==
    (srvAct \in {"busy", "working"} /\ link = "live") => (winLook = "pulse")

PassiveWaitYieldsToOutOfCredits ==
    (creditsOut /\ ~ActiveTrying /\ ~broken /\ link = "live") =>
        (srvAct = "idle" /\ winLook = "none")

CreditsHidesNonBroken ==
    (creditsOut /\ link = "live" /\ srvAct = "idle") => (winLook = "none")
=============================================================================
