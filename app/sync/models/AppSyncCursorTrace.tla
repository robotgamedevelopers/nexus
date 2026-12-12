------------------------ MODULE AppSyncCursorTrace ------------------------
(* Trace validation: binds AppSyncCursor.tla (R032, R033, R103, R239) to seeded runs of the real
   C++ SessionCursorEngine + Store + ServerSync + WindowSync in app/sync/tests/sync_walk.cpp --cursor. *)
EXTENDS AppSyncCursor, AppSyncCursorTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

KeepSessions == UNCHANGED <<priOpen, primary, closed, priDisk, secDisk>>

Step(r) ==
    CASE r.op = "toggle_open"    -> ToggleOpen /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_start"   -> ToggleStart /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_rec"     -> ToggleRec /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_hbusy"   -> ToggleHBusy /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_child"   -> ToggleChild /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_qprompt" -> ToggleQPrompt /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_qcont"   -> ToggleQCont /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_qbus"    -> ToggleQBus /\ KeepSessions /\ SyncViews
      [] r.op = "toggle_goal"    -> ToggleGoal /\ KeepSessions /\ SyncViews
      [] r.op = "wake"           -> StepSelfWake /\ KeepSessions /\ SyncViews /\ selfWake' = r.selfWake
      [] r.op = "retry"          -> ToggleRetry /\ KeepSessions /\ SyncViews
      [] r.op = "own"            -> StepOwn /\ KeepSessions /\ SyncViews /\ ownHeld' = r.ownHeld
      [] r.op = "ssh"            -> StepSsh /\ KeepSessions /\ SyncViews /\ sshState' = r.sshState
      [] r.op = "fault"          -> ToggleBroken /\ KeepSessions /\ SyncViews
      [] r.op = "credits"        -> ToggleCredits /\ KeepSessions /\ SyncViews
      [] r.op = "link"           -> ToggleLink /\ KeepSessions /\ SyncViews
      [] r.op = "close"          -> CloseSession(r.target) /\ SyncViews
      [] r.op = "failed_close"   -> FailedClose(r.target) /\ SyncViews
      [] r.op = "open"           -> OpenSession(r.target) /\ SyncViews
      [] r.op = "late_update"    -> LateUpdate(r.target) /\ SyncViews
      [] r.op = "restart"        -> ServerRestart /\ SyncViews
      [] r.op = "handover"       -> UNCHANGED vars
      [] r.op = "after_refusal"  -> UNCHANGED vars
      [] OTHER                   -> FALSE

TraceInit ==
    /\ Init
    /\ cursor = 1

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

\* Observed safety invariants checked directly against production readings in Trace[cursor],
\* so faulty trace mutants fail on their named safety invariant rather than generic Matches.
ObservedWaitingNeverGrey ==
    LET r == Trace[cursor] IN
    (PendingWaitActive /\ ~broken /\ ~creditsOut /\ link = "live") =>
        (r.winLook = "pulse" /\ r.act \in {"busy", "working"})

ObservedClosedStaysClosed ==
    LET r == Trace[cursor] IN
    /\ ("p" \in closed => ~r.priOpen)
    /\ ("s" \in closed => ~r.secOpen)

ObservedPrimaryIsOpen ==
    LET r == Trace[cursor] IN
    r.primary # "none" =>
        ((r.primary = "p" /\ r.priOpen) \/ (r.primary = "s" /\ r.secOpen))

ObservedMemoryMatchesDisk ==
    LET r == Trace[cursor] IN
    /\ r.priOpen = r.priDisk
    /\ r.secOpen = r.secDisk
    /\ r.diskPrimary = r.primary

Matches ==
    LET r == Trace[cursor] IN
    /\ (cursor = 1) = (r.op = "start")
    /\ (r.op = "after_refusal" => (r.act = "idle" /\ r.winLook = "grey"))
    /\ r.broken = broken
    /\ r.credits = creditsOut
    /\ r.linkLost = (link = "lost")
    /\ r.srvLook = ComputeWinLook(srvAct, creditsOut, "live")
    /\ r.eagerLoaded = notesLoaded
    /\ r.priOpen = priOpen
    /\ r.secOpen = secOpen
    /\ r.primary = primary
    /\ r.priDisk = priDisk
    /\ r.secDisk = secDisk
    /\ r.diskPrimary = primary
    /\ r.selfWake = selfWake
    /\ r.wakeRetry = wakeRetry
    /\ r.ownHeld = ownHeld
    /\ r.sshState = sshState
    /\ r.restarts = restarts
    /\ r.act = srvAct
    /\ r.winLook = winLook
=============================================================================
