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
   Sessions open and close: p (the first primary) and s. CloseSession re-picks the primary (the other
   open session, or none); only OpenSession (register_session) opens, and a LateUpdate (a state report
   for a closed session) is refused. Waits aimed at the primary land on the primary that is open.
   Row 3.8 (after commit): an edit commits first and becomes memory only after the commit. goalDisk, wakeDisk
   and stoppedDisk are the store's copies of the goal (a set_session_state field), the self-wake and the person's
   stop; each edit has a refused twin (a Failed action) that leaves memory and the store as they were. A commit whose
   outcome is uncertain (UncertainToggleGoal: the batch is durable, the caller is told failed) leaves memory behind
   the store, so the engine fails stop (storeFailed: it serves nothing) and FailStop reloads memory from the store,
   as v1 does (src/server/pass.h). A handover's bytes (hoGoal) are the old process's memory; the new engine reads
   the store (RestoreHandover).
   Bug = "none" passes all invariants; each reversed witness fails its targeted invariant. *)
EXTENDS Integers

CONSTANTS
    MaxRestarts,
    Bug  \* "none" | "lazy_notes" | "drop_self_wake" | "drop_wake_retry" | "drop_own" | "drop_ssh" | "drop_goal" | "passive_out_blue"
         \*      | "late_reopen" (a late update reopens a closed session) | "stale_primary" (close keeps the primary)
         \*      | "split_close" (a close whose commit fails still closes in memory)
         \*      | "split_open" (a registration whose commit fails still opens in memory, SYNC-2)
         \*      | "split_goal" (a refused state edit stays in memory, SYNC-3)
         \*      | "split_stop" (a refused blank_slate / prompted_by_person stays in memory, SYNC-7)
         \*      | "split_wake" (a refused schedule_wake stays in memory, SYNC-8)
         \*      | "handover_memory" (restore_handover adopts the old memory over the store, SYNC-4)
         \*      | "no_fail_stop" (after an uncertain commit the engine goes on serving, row 3.8 decision A/B)

VARIABLES
    openTurn,
    starting,
    recoveryOwed,
    harnessBusy,
    childAgents,     \* 0..1 (any active background children/programs)
    qPrompt,
    qCont,
    qBus,
    secOpen,         \* whether session s is open (for wakeSession fallback)
    priOpen,         \* whether session p is open
    primary,         \* "p" | "s" | "none": the AI's primary session
    closed,          \* ghost SUBSET {"p", "s"}: closed and not since explicitly opened
    priDisk,         \* whether the store holds p's session record (what open() loads)
    secDisk,         \* whether the store holds s's session record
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
    winLook,         \* "grey" | "pulse" | "red" | "outline" | "none"
    goalDisk,        \* the store's goal (sess record)
    wakeDisk,        \* the store's self-wake
    stopped,         \* memory: the person stopped the AI (blank_slate; prompted_by_person ends it)
    stoppedDisk,     \* the store's stop
    storeFailed,     \* an I/O or uncertain commit failed the store: the engine serves nothing until FailStop
    hoGoal           \* "none" | "on" | "off": the goal in handover bytes saved from memory

vars == <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus,
          secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded,
          broken, creditsOut, link, restarts, srvAct, winLook, priOpen, primary, closed, priDisk, secDisk,
          goalDisk, wakeDisk, stopped, stoppedDisk, storeFailed, hoGoal>>

IsOpenIn(x, po, so) == IF x = "p" THEN po ELSE so
\* A wait aimed at target t ("primary" or "secondary" = s) lands on the open primary (wake_session).
TP(t, so, po, pr) ==
    /\ pr # "none" /\ IsOpenIn(pr, po, so)
    /\ (t = "primary" \/ (t = "secondary" /\ (~so \/ pr = "s")))

SelfWakeTargetsPrimary == TP(selfWake, secOpen, priOpen, primary)
OwnTargetsPrimary == TP(ownHeld, secOpen, priOpen, primary)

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
                               TP(selfWake', secOpen', priOpen', primary'),
                               wakeRetry',
                               TP(ownHeld', secOpen', priOpen', primary'),
                               sshState', goalActive', notesLoaded', broken', creditsOut')
    /\ winLook' = ComputeWinLook(srvAct', creditsOut', link')

TypeOK ==
    /\ openTurn \in BOOLEAN /\ starting \in BOOLEAN /\ recoveryOwed \in BOOLEAN /\ harnessBusy \in BOOLEAN
    /\ childAgents \in 0..1
    /\ qPrompt \in BOOLEAN /\ qCont \in BOOLEAN /\ qBus \in BOOLEAN
    /\ secOpen \in BOOLEAN /\ priOpen \in BOOLEAN
    /\ primary \in {"p", "s", "none"} /\ closed \subseteq {"p", "s"}
    /\ priDisk \in BOOLEAN /\ secDisk \in BOOLEAN
    /\ selfWake \in {"none", "primary", "secondary"} /\ wakeRetry \in BOOLEAN
    /\ ownHeld \in {"none", "primary", "secondary"} /\ sshState \in {"none", "running", "uncollected"}
    /\ goalActive \in BOOLEAN /\ notesLoaded \in BOOLEAN
    /\ broken \in BOOLEAN /\ creditsOut \in BOOLEAN
    /\ link \in {"live", "lost"}
    /\ restarts \in 0..MaxRestarts
    /\ srvAct \in {"idle", "busy", "working", "down"}
    /\ winLook \in {"grey", "pulse", "red", "outline", "none"}
    /\ goalDisk \in BOOLEAN /\ wakeDisk \in {"none", "primary", "secondary"}
    /\ stopped \in BOOLEAN /\ stoppedDisk \in BOOLEAN /\ storeFailed \in BOOLEAN
    /\ hoGoal \in {"none", "on", "off"}

Init ==
    /\ openTurn = FALSE /\ starting = FALSE /\ recoveryOwed = FALSE /\ harnessBusy = FALSE
    /\ childAgents = 0
    /\ qPrompt = FALSE /\ qCont = FALSE /\ qBus = FALSE
    /\ secOpen = TRUE /\ priOpen = TRUE /\ primary = "p" /\ closed = {}
    /\ priDisk = TRUE /\ secDisk = TRUE
    /\ selfWake = "none" /\ wakeRetry = FALSE /\ ownHeld = "none"
    /\ sshState = "none" /\ goalActive = FALSE /\ notesLoaded = TRUE
    /\ broken = FALSE /\ creditsOut = FALSE /\ link = "live" /\ restarts = 0
    /\ srvAct = "idle" /\ winLook = "grey"
    /\ goalDisk = FALSE /\ wakeDisk = "none" /\ stopped = FALSE /\ stoppedDisk = FALSE
    /\ storeFailed = FALSE /\ hoGoal = "none"

ToggleOpen == /\ openTurn' = ~openTurn /\ UNCHANGED <<starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleStart == /\ starting' = ~starting /\ UNCHANGED <<openTurn, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleRec == /\ recoveryOwed' = ~recoveryOwed /\ UNCHANGED <<openTurn, starting, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleHBusy == /\ harnessBusy' = ~harnessBusy /\ UNCHANGED <<openTurn, starting, recoveryOwed, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleChild == /\ childAgents' = 1 - childAgents /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleQPrompt == /\ qPrompt' = ~qPrompt /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qCont, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleQCont == /\ qCont' = ~qCont /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qBus, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
ToggleQBus == /\ qBus' = ~qBus /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
lookIn == <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, selfWake, wakeRetry,
            ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>
SetOpen(x, b) == IF x = "p" THEN priOpen' = b /\ secOpen' = secOpen ELSE secOpen' = b /\ priOpen' = priOpen
SetDisk(x, b) == IF x = "p" THEN priDisk' = b /\ secDisk' = secDisk ELSE secDisk' = b /\ priDisk' = priDisk
Other(x) == IF x = "p" THEN "s" ELSE "p"

\* SessionCursorEngine::close_session: the primary moves to the other open session, or to none.
CloseSession(x) ==
    /\ IsOpenIn(x, priOpen, secOpen)
    /\ SetOpen(x, FALSE)
    /\ SetDisk(x, FALSE)
    /\ closed' = closed \cup {x}
    /\ primary' = IF primary = x /\ Bug # "stale_primary"
                  THEN (IF IsOpenIn(Other(x), priOpen, secOpen) THEN Other(x) ELSE "none")
                  ELSE primary
    /\ UNCHANGED lookIn

\* close_session whose store transaction fails: the close is reported failed and memory is put back, so
\* nothing changes. "split_close" is the old code: memory closed, the store still open.
FailedClose(x) ==
    /\ IsOpenIn(x, priOpen, secOpen)
    /\ IF Bug = "split_close"
       THEN /\ SetOpen(x, FALSE)
            /\ closed' = closed \cup {x}
            /\ primary' = IF primary = x THEN (IF IsOpenIn(Other(x), priOpen, secOpen) THEN Other(x) ELSE "none")
                          ELSE primary
       ELSE UNCHANGED <<priOpen, secOpen, closed, primary>>
    /\ UNCHANGED <<priDisk, secDisk>>
    /\ UNCHANGED lookIn

\* register_session: the explicit open, the only way a closed session comes back.
OpenSession(x) ==
    /\ ~IsOpenIn(x, priOpen, secOpen)
    /\ SetOpen(x, TRUE)
    /\ SetDisk(x, TRUE)
    /\ closed' = closed \ {x}
    /\ primary' = IF primary = "none" THEN x ELSE primary
    /\ UNCHANGED lookIn

\* register_session whose commit is refused (SYNC-2): told failed, nothing changes, so the engine's is_open gate
\* registers it again. "split_open" is the old code: memory opened (and took the primary), the store did not.
FailedOpen(x) ==
    /\ ~IsOpenIn(x, priOpen, secOpen)
    /\ IF Bug = "split_open"
       THEN /\ SetOpen(x, TRUE)
            /\ closed' = closed \ {x}
            /\ primary' = IF primary = "none" THEN x ELSE primary
       ELSE UNCHANGED <<priOpen, secOpen, closed, primary>>
    /\ UNCHANGED <<priDisk, secDisk>>
    /\ UNCHANGED lookIn

\* set_session_state for a closed session (a driver report that arrives late): refused.
LateUpdate(x) ==
    /\ ~IsOpenIn(x, priOpen, secOpen)
    /\ IF Bug = "late_reopen" THEN SetOpen(x, TRUE) /\ SetDisk(x, TRUE) ELSE UNCHANGED <<priOpen, secOpen, priDisk, secDisk>>
    /\ UNCHANGED <<primary, closed>>
    /\ UNCHANGED lookIn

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
    \* open() loads the open set from the store and re-picks (and writes) a primary that is not open.
    /\ priOpen' = priDisk /\ secOpen' = secDisk
    /\ primary' = IF primary # "none" /\ IsOpenIn(primary, priDisk, secDisk) THEN primary
                  ELSE IF priDisk THEN "p" ELSE IF secDisk THEN "s" ELSE "none"
    /\ ~storeFailed
    /\ goalActive' = goalDisk /\ selfWake' = wakeDisk /\ stopped' = stoppedDisk
    /\ UNCHANGED <<recoveryOwed, qPrompt, qCont, qBus, wakeRetry, ownHeld, sshState, broken, creditsOut, link,
                   closed, priDisk, secDisk, goalDisk, wakeDisk, stoppedDisk, storeFailed, hoGoal>>

\* ---- Row 3.8: commit first, refused twins, fail stop, handover ----
durableIn == <<goalDisk, wakeDisk, stopped, stoppedDisk, storeFailed, hoGoal>>
openIn == <<priOpen, secOpen, primary, closed, priDisk, secDisk>>
waitIn == <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake, wakeRetry,
            ownHeld, sshState, goalActive, notesLoaded, broken, creditsOut, link, restarts>>

\* set_session_state (and the credits book) write the whole session record from memory: the goal and the stop
\* reach the store with every such commit.
SessionCommit ==
    /\ (ToggleOpen \/ ToggleStart \/ ToggleRec \/ ToggleHBusy \/ ToggleChild \/ ToggleQPrompt \/ ToggleQCont \/ ToggleQBus
        \/ ToggleGoal \/ ToggleBroken \/ ToggleCredits)
    /\ goalDisk' = goalActive' /\ stoppedDisk' = stopped
    /\ UNCHANGED <<wakeDisk, stopped, storeFailed, hoGoal>>

\* The wait setters write their own record.
WaitCommit ==
    /\ (StepSelfWake \/ ToggleRetry \/ StepOwn \/ StepSsh)
    /\ wakeDisk' = selfWake'
    /\ UNCHANGED <<goalDisk, stopped, stoppedDisk, storeFailed, hoGoal>>

\* set_session_state refused (the store's payload cap, a validation refusal): told failed, memory as before.
FailedToggleGoal ==
    /\ IF Bug = "split_goal" THEN goalActive' = ~goalActive ELSE UNCHANGED goalActive
    /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake,
                   wakeRetry, ownHeld, sshState, notesLoaded, broken, creditsOut, link, restarts>>
    /\ UNCHANGED durableIn

\* schedule_wake refused (SYNC-8, standing for the wait, ownership, ssh and credits setters).
FailedStepSelfWake ==
    /\ IF Bug = "split_wake" THEN selfWake' \in ({"none", "primary", "secondary"} \ {selfWake}) ELSE UNCHANGED selfWake
    /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, goalActive,
                   wakeRetry, ownHeld, sshState, notesLoaded, broken, creditsOut, link, restarts>>
    /\ UNCHANGED durableIn

\* blank_slate (SYNC-7): the AI stopped, its self-wakes delivered, in one commit; prompted_by_person ends the stop.
BlankSlate ==
    /\ ~stopped
    /\ stopped' = TRUE /\ stoppedDisk' = TRUE /\ selfWake' = "none" /\ wakeDisk' = "none"
    /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, goalActive,
                   wakeRetry, ownHeld, sshState, notesLoaded, broken, creditsOut, link, restarts>>
    /\ UNCHANGED <<goalDisk, storeFailed, hoGoal>>
PromptedByPerson ==
    /\ stopped
    /\ stopped' = FALSE /\ stoppedDisk' = FALSE
    /\ UNCHANGED waitIn
    /\ UNCHANGED <<goalDisk, wakeDisk, storeFailed, hoGoal>>
FailedStop ==
    /\ IF Bug = "split_stop" THEN stopped' = ~stopped ELSE UNCHANGED stopped
    /\ UNCHANGED waitIn
    /\ UNCHANGED <<goalDisk, wakeDisk, stoppedDisk, storeFailed, hoGoal>>

\* A goal edit whose commit is uncertain: the batch is durable, the caller is told failed and memory is unchanged.
\* The store has failed (sticky): the engine fails stop. "no_fail_stop" goes on serving from the stale memory.
UncertainToggleGoal ==
    /\ goalDisk' = ~goalActive
    /\ storeFailed' = (Bug # "no_fail_stop")
    /\ UNCHANGED waitIn
    /\ UNCHANGED <<wakeDisk, stopped, stoppedDisk, hoGoal>>

\* The engine exits and core restarts it: memory is read from the reopened store, and live process state is gone.
FailStop ==
    /\ storeFailed
    /\ storeFailed' = FALSE
    /\ openTurn' = FALSE /\ starting' = FALSE /\ harnessBusy' = FALSE /\ childAgents' = 0
    /\ priOpen' = priDisk /\ secOpen' = secDisk
    /\ primary' = IF primary # "none" /\ IsOpenIn(primary, priDisk, secDisk) THEN primary
                  ELSE IF priDisk THEN "p" ELSE IF secDisk THEN "s" ELSE "none"
    /\ goalActive' = goalDisk /\ selfWake' = wakeDisk /\ stopped' = stoppedDisk
    /\ hoGoal' = "none"
    /\ UNCHANGED <<recoveryOwed, qPrompt, qCont, qBus, wakeRetry, ownHeld, sshState, notesLoaded, broken, creditsOut, link,
                   restarts, closed, priDisk, secDisk, goalDisk, wakeDisk, stoppedDisk>>

\* save_handover: the bytes are the old process's memory. restore_handover in the new engine reads the store.
SaveHandover ==
    /\ hoGoal = "none"
    /\ hoGoal' = IF goalActive THEN "on" ELSE "off"
    /\ UNCHANGED waitIn
    /\ UNCHANGED <<goalDisk, wakeDisk, stopped, stoppedDisk, storeFailed>>
RestoreHandover ==
    /\ hoGoal # "none"
    /\ goalActive' = IF Bug = "handover_memory" THEN hoGoal = "on" ELSE goalDisk
    /\ hoGoal' = "none"
    /\ UNCHANGED <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus, secOpen, selfWake,
                   wakeRetry, ownHeld, sshState, notesLoaded, broken, creditsOut, link, restarts>>
    /\ UNCHANGED <<goalDisk, wakeDisk, stopped, stoppedDisk, storeFailed>>

Next ==
    /\ \/ /\ ~storeFailed
          /\ \/ /\ (SessionCommit \/ WaitCommit \/ (ToggleLink /\ UNCHANGED durableIn))
                /\ UNCHANGED <<priOpen, primary, closed, priDisk, secDisk>>
             \/ ServerRestart
             \/ /\ \E x \in {"p", "s"} : CloseSession(x) \/ OpenSession(x) \/ LateUpdate(x) \/ FailedClose(x) \/ FailedOpen(x)
                /\ UNCHANGED durableIn
             \/ (FailedToggleGoal \/ FailedStepSelfWake \/ BlankSlate \/ PromptedByPerson \/ FailedStop \/ UncertainToggleGoal
                 \/ SaveHandover \/ RestoreHandover) /\ UNCHANGED openIn
       \/ FailStop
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

\* A closed session stays closed unless explicitly opened (no late update, no close, reopens it).
ClosedStaysClosed == \A x \in closed : ~IsOpenIn(x, priOpen, secOpen)

\* The primary is never a closed session.
PrimaryIsOpen == primary # "none" => IsOpenIn(primary, priOpen, secOpen)

\* While the engine serves (its store has not failed), memory and the store agree: which sessions are open, after
\* any close or open, failed or not; the goal, the self-wake and the stop, after any edit, refused or not, and after
\* a handover. After an uncertain commit they may not: the engine serves nothing until FailStop reloads it.
MemoryMatchesDisk ==
    ~storeFailed =>
        /\ priOpen = priDisk /\ secOpen = secDisk
        /\ goalActive = goalDisk /\ selfWake = wakeDisk /\ stopped = stoppedDisk

CreditsHidesNonBroken ==
    (creditsOut /\ link = "live" /\ srvAct = "idle") => (winLook = "none")
=============================================================================
