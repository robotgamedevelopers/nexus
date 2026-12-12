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
   and a wait on another AI's reply (Glenn, 2026-12-12: "When you are waiting for her reply, you should
   not have a grey pip, but a blue one."; SessionCursorEngine::note_bus_send, AwaitRecord): an untimed
   send to another AI starts one (AwaitSent), aimed at the session it was sent from; a timed send or a
   send to the AI's own tabs starts none (OtherSend). It ends (AwaitEnds) on the first of: a reply from
   that AI, that AI stopped or off duty ("away"), down, idle since the message ("done"), the hour
   (kAwaitReplyMs), or the AI's own /stop, which drops all its waits. Waits are kept in memory only, so
   a ServerRestart holds none. The ghost awaitOwed is what the design says the engine must hold.
   Sessions open and close: p (the first primary) and s. CloseSession re-picks the primary (the other
   open session, or none); only OpenSession (register_session) opens, and a LateUpdate (a state report
   for a closed session) is refused. Waits aimed at the primary land on the primary that is open.
   Bug = "none" passes all invariants; each reversed witness fails its targeted invariant. *)
EXTENDS Integers

CONSTANTS
    MaxRestarts,
    Bug  \* "none" | "lazy_notes" | "drop_self_wake" | "drop_wake_retry" | "drop_own" | "drop_ssh" | "drop_goal" | "passive_out_blue"
         \*      | "late_reopen" (a late update reopens a closed session) | "stale_primary" (close keeps the primary)
         \*      | "split_close" (a close whose commit fails still closes in memory)
         \*      | "drop_await" (a wait on a reply shows grey) | "await_self_send" | "await_timed_send"
         \*        (those sends start a wait) | "keep_on_reply" | "keep_on_away" | "keep_on_down"
         \*        | "keep_on_done" | "keep_on_hour" | "keep_on_stop" (that end leaves the wait held)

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
    awaitHeld,       \* "none" | "primary" | "secondary": the engine's wait on a reply, by the session sent from
    awaitOwed        \* ghost: a wait the design says is live (an AI-to-AI send, none of its ends since)

vars == <<openTurn, starting, recoveryOwed, harnessBusy, childAgents, qPrompt, qCont, qBus,
          secOpen, selfWake, wakeRetry, ownHeld, sshState, goalActive, notesLoaded,
          broken, creditsOut, link, restarts, srvAct, winLook, priOpen, primary, closed, priDisk, secDisk,
          awaitHeld, awaitOwed>>

awaitVars == <<awaitHeld, awaitOwed>>

IsOpenIn(x, po, so) == IF x = "p" THEN po ELSE so
\* A wait aimed at target t ("primary" or "secondary" = s) lands on the open primary (wake_session).
TP(t, so, po, pr) ==
    /\ pr # "none" /\ IsOpenIn(pr, po, so)
    /\ (t = "primary" \/ (t = "secondary" /\ (~so \/ pr = "s")))

SelfWakeTargetsPrimary == TP(selfWake, secOpen, priOpen, primary)
OwnTargetsPrimary == TP(ownHeld, secOpen, priOpen, primary)
AwaitTargetsPrimary == TP(awaitHeld, secOpen, priOpen, primary)

ActiveTrying ==
    \/ openTurn \/ harnessBusy \/ childAgents > 0
    \/ (~broken /\ (starting \/ (recoveryOwed /\ ~creditsOut) \/ qPrompt \/ qCont \/ qBus))

PendingWaitActive ==
    \/ openTurn \/ starting \/ (recoveryOwed /\ ~creditsOut) \/ harnessBusy \/ childAgents > 0
    \/ qPrompt \/ qCont \/ qBus
    \/ SelfWakeTargetsPrimary \/ wakeRetry \/ OwnTargetsPrimary
    \/ sshState # "none" \/ goalActive
    \/ AwaitTargetsPrimary

ComputeSrvAct(ot, st, ro, hb, ca, qp, qc, qb, swp, wr, ownp, ss, ga, nl, br, co, awp) ==
    IF ot \/ hb THEN "busy"
    ELSE IF ca > 0 THEN "working"
    ELSE IF br THEN "down"
    ELSE IF st \/ (ro /\ ~co) \/ qp \/ qc \/ qb THEN "busy"
    ELSE IF (~co \/ Bug = "passive_out_blue") /\
            (  (nl /\ swp /\ Bug # "drop_self_wake")
            \/ (nl /\ wr /\ Bug # "drop_wake_retry")
            \/ (nl /\ ownp /\ Bug # "drop_own")
            \/ (ss # "none" /\ Bug # "drop_ssh")
            \/ (ga /\ Bug # "drop_goal")
            \/ (awp /\ Bug # "drop_await")) THEN "working"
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
                               sshState', goalActive', notesLoaded', broken', creditsOut',
                               TP(awaitHeld', secOpen', priOpen', primary'))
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
    /\ awaitHeld \in {"none", "primary", "secondary"} /\ awaitOwed \in BOOLEAN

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
    /\ awaitHeld = "none" /\ awaitOwed = FALSE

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
    \* Waits on replies are kept in memory only: a server that starts again holds none.
    /\ awaitHeld' = "none" /\ awaitOwed' = FALSE
    /\ UNCHANGED <<recoveryOwed, qPrompt, qCont, qBus, selfWake, wakeRetry, ownHeld, sshState, goalActive, broken, creditsOut, link,
                   closed, priDisk, secDisk>>

\* note_bus_send: an untimed send to another AI of this nexus from session t (or a fresh send from another
\* session: the wait moves to it).
AwaitSent(t) ==
    /\ awaitHeld' = t
    /\ awaitOwed' = TRUE

\* A timed send (a wake) or a send to the AI's own tabs: no wait starts, and none ends.
OtherSend(kind, t) ==
    /\ awaitOwed' = awaitOwed
    /\ awaitHeld' = IF (kind = "self" /\ Bug = "await_self_send") \/ (kind = "timed" /\ Bug = "await_timed_send")
                    THEN t ELSE awaitHeld

\* The first end of a wait: a reply (note_bus_send from the peer), the peer stopped or off duty
\* (note_ai_unavailable), down or done (set_session_state of the peer: settle_awaits_on), the hour
\* (expire_awaits), or the AI's own /stop (note_ai_stopped). Each bug keeps the wait on one end.
KeepBug(cause) == "keep_on_" \o cause
AwaitEnds(cause) ==
    /\ awaitOwed' = FALSE
    /\ awaitHeld' = IF Bug = KeepBug(cause) THEN awaitHeld ELSE "none"

AwaitStep ==
    \/ \E t \in {"primary", "secondary"} :
          \/ AwaitSent(t)
          \/ \E kind \in {"self", "timed"} : OtherSend(kind, t)
    \/ \E cause \in {"reply", "away", "down", "done", "hour", "stop"} : AwaitEnds(cause)

Next ==
    /\ \/ /\ (ToggleOpen \/ ToggleStart \/ ToggleRec \/ ToggleHBusy \/ ToggleChild
             \/ ToggleQPrompt \/ ToggleQCont \/ ToggleQBus
             \/ StepSelfWake \/ ToggleRetry \/ StepOwn \/ StepSsh \/ ToggleGoal
             \/ ToggleBroken \/ ToggleCredits \/ ToggleLink)
          /\ UNCHANGED <<priOpen, primary, closed, priDisk, secDisk>>
          /\ UNCHANGED awaitVars
       \/ ServerRestart
       \/ /\ \E x \in {"p", "s"} : CloseSession(x) \/ OpenSession(x) \/ LateUpdate(x) \/ FailedClose(x)
          /\ UNCHANGED awaitVars
       \/ /\ AwaitStep
          /\ UNCHANGED lookIn
          /\ UNCHANGED <<secOpen, priOpen, primary, closed, priDisk, secDisk>>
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

\* Memory and the store agree on which sessions are open, after any close, failed or not.
MemoryMatchesDisk == priOpen = priDisk /\ secOpen = secDisk

\* The engine holds a wait on a reply exactly while the design says one is live: started only by an untimed
\* send to another AI, and gone at the first of its ends (each keep_on_* bug fails this) or a restart.
AwaitHeldIffOwed == (awaitHeld # "none") <=> awaitOwed

CreditsHidesNonBroken ==
    (creditsOut /\ link = "live" /\ srvAct = "idle") => (winLook = "none")
=============================================================================
