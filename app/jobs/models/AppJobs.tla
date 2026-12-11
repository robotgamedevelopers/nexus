------------------------------- MODULE AppJobs -------------------------------
(***************************************************************************)
(* nexus engine, layer A6: jobs, timers, reserve slots, ledger & audit log *)
(* (app/jobs/jobs.h, docs/design/nexus-2-layers.md A6).                    *)
(*                                                                         *)
(* Mode "ok" is the implementation. Ten reversed witnesses:               *)
(*   "overcapacity"   Reserve admits slots above capacity or beside excl   *)
(*   "stacktimer"     Duplicate-key timer stacks instead of replacing      *)
(*   "dropendedwork"  Server crash/restart drops unconfirmed ended-work    *)
(*   "autostart"      Engine restarts ended background work unasked        *)
(*   "symlinkescape"  Housekeeping follows symlink / deletes unsafe target *)
(*   "unwalledjob"    Non-admin job spawned without a WallSpec             *)
(*   "loseonrestart"  A committed job record is lost across a restart      *)
(*   "drainplan"      Drain reads every lent channel after stdin by        *)
(*                    position (run_walled_command before PR #1270's fix): *)
(*                    it eats the wall plan the walled child shares        *)
(*   "drainfirst3"    Drain reads lent indices 1..2 by position (the       *)
(*                    drain_end = 3 cap): a plan lent before stdout is     *)
(*                    eaten, and an output after it is never drained       *)
(*   "unauditedaction" A guarded action (a spawn, a timer post or fire, a  *)
(*                    declaration, an ended-work notice or confirmation)   *)
(*                    happens, or housekeeping removes a directory, while  *)
(*                    the audit log cannot be written                      *)
(*                    (app/jobs/audit_gate.h: before this, the result of   *)
(*                    audit_.record was discarded or told after the act)   *)
(*                                                                         *)
(* Channel layout: a walled job lends stdin, stdout, stderr and the wall   *)
(* plan (the memfd nexus-wall-exec reads with --plan-fd, one open file     *)
(* description shared with the child), in any order a wall may append,     *)
(* with or without a further channel (a dial fd). The engine drains by     *)
(* name, stdout and stderr only, and closes its copy of the plan at lend.  *)
(***************************************************************************)
EXTENDS Integers, FiniteSets, Sequences

CONSTANTS Owners, Capacity, Timers, Keys, Mode, MaxRestarts, MaxNow, MaxJobs

ASSUME Mode \in {"ok", "overcapacity", "stacktimer", "dropendedwork", "autostart", "symlinkescape", "unwalledjob",
                 "loseonrestart", "drainplan", "drainfirst3", "unauditedaction"}
ASSUME Capacity >= 2 /\ MaxNow >= 1 /\ MaxJobs >= 1

VARIABLES
    up,               \* engine running
    restarts,         \* restart/swap count
    now,              \* logical clock (0..MaxNow)
    jobState,         \* "none", "starting", "running", "ended"
    jobWalled,        \* whether active job carries a WallSpec (or admin exemption)
    jobCommitted,     \* durable job record committed before any crash/restart
    jobsStarted,      \* number of explicit job starts (0..MaxJobs)
    endedOwed,        \* durable unconfirmed ended-work notices owed
    endedCarried,     \* durable flag: notice written into driver turn
    endedArrived,     \* in-memory: driver received notice bytes
    timerKey,         \* [Timers -> Keys \cup {0}]
    timerDue,         \* [Timers -> 0..(MaxNow + 2)], 0 = inactive/cleared
    timerLastAt,      \* [Timers -> -1..MaxNow]
    resHeld,          \* [Owners -> 0..Capacity]
    resExcl,          \* [Owners -> BOOLEAN]
    resSaid,          \* last reported available slot count
    ownActive,        \* declared and not yet released
    auditKinds,       \* subset of {"job", "timer", "reserve", "own", "hk", "restart"}
    faultUnwalled,
    faultAutoRestart,
    faultDroppedEnded,
    faultHousekeepEscape,
    faultAuditShrink,
    faultLedgerDropped,
    faultTimerBurst,
    jobChans,         \* the lent channel names, in lend order (<<>> before a spawn)
    planLeft,         \* the wall plan's bytes are still unread in the description the child shares
    faultPlanDrained, \* the engine read the wall plan (the child then finds EOF: exit 126)
    auditUp,          \* the audit sink can write a record (a full disk or a broken file makes it FALSE)
    faultUnaudited    \* a guarded action happened with no audit record

chanVars == <<jobChans, planLeft, faultPlanDrained>>
auditVars == <<auditUp, faultUnaudited>>

vars == <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
          timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
          faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink,
          faultLedgerDropped, faultTimerBurst, jobChans, planLeft, faultPlanDrained, auditUp, faultUnaudited>>

\* The layouts a walled job may lend: the plan after the three standard channels (Linux today), after a further
\* channel, or before stdout (a wall that appends in another order). An unwalled job lends no plan.
WalledLayouts == {<<"stdin", "stdout", "stderr", "wall-plan">>,
                  <<"stdin", "stdout", "stderr", "dial", "wall-plan">>,
                  <<"stdin", "wall-plan", "stdout", "stderr">>}
UnwalledLayout == <<"stdin", "stdout", "stderr">>
Outputs == {"stdout", "stderr"}

\* The lent indices the engine drains. "ok": by name. The witnesses: by position.
DrainIdx(ch) ==
    CASE Mode = "drainplan"   -> {i \in 2..Len(ch) : TRUE}
      [] Mode = "drainfirst3" -> {i \in 2..Len(ch) : i <= 3}
      [] OTHER                -> {i \in 1..Len(ch) : ch[i] \in Outputs}
\* Whether the engine keeps its lent copy of channel i ("ok" closes the plan's at lend).
EngineHolds(ch, i) == Mode \in {"drainplan", "drainfirst3"} \/ ch[i] # "wall-plan"
HasPlan(ch) == \E i \in 1..Len(ch) : ch[i] = "wall-plan"

RECURSIVE SumOver(_, _)
SumOver(f, S) == IF S = {} THEN 0 ELSE LET x == CHOOSE y \in S : TRUE IN f[x] + SumOver(f, S \ {x})

Used(h, x) == IF \E o \in Owners : x[o] THEN Capacity ELSE SumOver(h, Owners)
Free(h, x) == IF Capacity >= Used(h, x) THEN Capacity - Used(h, x) ELSE 0

Init ==
    /\ up = TRUE
    /\ restarts = 0
    /\ now = 0
    /\ jobState = "none"
    /\ jobWalled = TRUE
    /\ jobCommitted = FALSE
    /\ jobsStarted = 0
    /\ endedOwed = 0
    /\ endedCarried = FALSE
    /\ endedArrived = FALSE
    /\ timerKey = [t \in Timers |-> 0]
    /\ timerDue = [t \in Timers |-> 0]
    /\ timerLastAt = [t \in Timers |-> -1]
    /\ resHeld = [o \in Owners |-> 0]
    /\ resExcl = [o \in Owners |-> FALSE]
    /\ resSaid = Capacity
    /\ ownActive = FALSE
    /\ auditKinds = {}
    /\ faultUnwalled = FALSE
    /\ faultAutoRestart = FALSE
    /\ faultDroppedEnded = FALSE
    /\ faultHousekeepEscape = FALSE
    /\ faultAuditShrink = FALSE
    /\ faultLedgerDropped = FALSE
    /\ faultTimerBurst = FALSE
    /\ jobChans = <<>>
    /\ planLeft = FALSE
    /\ faultPlanDrained = FALSE
    /\ auditUp = TRUE
    /\ faultUnaudited = FALSE

\* A guarded action fails closed (app/jobs/audit_gate.h): it happens only when its record is written. A stop (job
\* exit, timer cancel, release) and a refusal are never held back by the log, so they are not guarded.
Audited ==
    /\ (auditUp \/ Mode = "unauditedaction")
    /\ faultUnaudited' = (faultUnaudited \/ ~auditUp)
    /\ UNCHANGED auditUp

\* The audit sink stops writing (a full disk, a removed file) and comes back.
AuditFails ==
    /\ auditUp /\ auditUp' = FALSE
    /\ UNCHANGED faultUnaudited
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink,
                   faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars

AuditRecovers ==
    /\ ~auditUp /\ auditUp' = TRUE
    /\ UNCHANGED faultUnaudited
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink,
                   faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars

----------------------------------------------------------------------------
\* Walled held-process jobs & EndedWork durable notices

SpawnJob(walled) ==
    /\ up /\ jobState = "none" /\ jobsStarted < MaxJobs
    /\ (walled = TRUE \/ Mode = "unwalledjob")
    /\ jobState' = "running"
    /\ jobWalled' = walled
    /\ jobCommitted' = TRUE
    /\ jobsStarted' = jobsStarted + 1
    /\ faultUnwalled' = (faultUnwalled \/ ~walled)
    /\ auditKinds' = auditKinds \cup {"job"}
    /\ \E lay \in (IF walled THEN WalledLayouts ELSE {UnwalledLayout}) : jobChans' = lay
    /\ planLeft' = walled
    /\ UNCHANGED faultPlanDrained
    /\ UNCHANGED <<up, restarts, now, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ Audited

BeginSpawn(walled) ==
    /\ up /\ jobState = "none" /\ jobsStarted < MaxJobs
    /\ (walled = TRUE \/ Mode = "unwalledjob")
    /\ jobState' = "starting"
    /\ jobWalled' = walled
    /\ jobCommitted' = TRUE
    /\ jobsStarted' = jobsStarted + 1
    /\ faultUnwalled' = (faultUnwalled \/ ~walled)
    /\ auditKinds' = auditKinds \cup {"job"}
    /\ \E lay \in (IF walled THEN WalledLayouts ELSE {UnwalledLayout}) : jobChans' = lay
    /\ planLeft' = walled
    /\ UNCHANGED faultPlanDrained
    /\ UNCHANGED <<up, restarts, now, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ Audited

FinishSpawn ==
    /\ up /\ jobState = "starting"
    /\ jobState' = "running"
    /\ UNCHANGED <<up, restarts, now, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

JobExit ==
    /\ up /\ jobState = "running"
    /\ jobState' = "ended"
    /\ endedOwed' = endedOwed + 1
    /\ endedCarried' = FALSE
    /\ endedArrived' = FALSE
    /\ auditKinds' = auditKinds \cup {"job"}
    /\ UNCHANGED <<up, restarts, now, jobWalled, jobCommitted, jobsStarted,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

RetireJob ==
    /\ up /\ jobState = "ended"
    /\ jobState' = "none"
    /\ jobCommitted' = FALSE
    /\ UNCHANGED <<up, restarts, now, jobWalled, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

AutoRestartEnded ==
    /\ Mode = "autostart" /\ up /\ jobState = "ended"
    /\ jobState' = "running"
    /\ faultAutoRestart' = TRUE
    /\ auditKinds' = auditKinds \cup {"job"}
    /\ UNCHANGED <<up, restarts, now, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultUnwalled, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

NoticeWrite ==
    /\ up /\ endedOwed > 0 /\ ~endedCarried
    /\ endedCarried' = TRUE
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ Audited

NoticePipe ==
    /\ up /\ endedCarried /\ ~endedArrived
    /\ endedArrived' = TRUE
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

NoticeConfirm ==
    /\ up /\ endedArrived
    /\ endedOwed' = 0
    /\ endedCarried' = FALSE
    /\ endedArrived' = FALSE
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ Audited

----------------------------------------------------------------------------
\* Engine restart/swap

EngineStopCrash ==
    /\ up /\ restarts < MaxRestarts
    /\ up' = FALSE
    /\ restarts' = restarts + 1
    /\ endedArrived' = FALSE
    /\ endedCarried' = FALSE
    /\ IF Mode = "dropendedwork" /\ endedOwed > 0
       THEN /\ endedOwed' = 0
            /\ faultDroppedEnded' = TRUE
       ELSE UNCHANGED <<endedOwed, faultDroppedEnded>>
    /\ IF Mode = "loseonrestart" /\ jobCommitted
       THEN jobState' = "none"
       ELSE UNCHANGED jobState
    /\ UNCHANGED <<now, jobWalled, jobCommitted, jobsStarted,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

EngineStart ==
    /\ ~up
    /\ up' = TRUE
    /\ auditKinds' = auditKinds \cup {"restart"}
    /\ UNCHANGED <<restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

----------------------------------------------------------------------------
\* Repeating/keyed timers

PostTimer(t, k) ==
    /\ up /\ timerKey[t] = 0 /\ (\A u \in Timers : u < t => timerKey[u] # 0)
    /\ LET replaced == IF Mode = "stacktimer" THEN {} ELSE {u \in Timers : timerDue[u] # 0 /\ timerKey[u] = k}
       IN /\ timerKey' = [timerKey EXCEPT ![t] = k]
          /\ timerDue' = [u \in Timers |-> IF u = t THEN now + 1 ELSE IF u \in replaced THEN 0 ELSE timerDue[u]]
    /\ auditKinds' = auditKinds \cup {"timer"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ Audited

DeliverTimer(t) ==
    /\ up /\ timerDue[t] # 0 /\ timerDue[t] <= now
    /\ faultTimerBurst' = (faultTimerBurst \/ timerLastAt[t] = now)
    /\ timerLastAt' = [timerLastAt EXCEPT ![t] = now]
    /\ timerDue' = [timerDue EXCEPT ![t] = now + 1]
    /\ auditKinds' = auditKinds \cup {"timer"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, resHeld, resExcl, resSaid, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped>>
    /\ UNCHANGED chanVars
    /\ Audited

CancelTimer(t) ==
    /\ up /\ timerDue[t] # 0
    /\ timerDue' = [timerDue EXCEPT ![t] = 0]
    /\ auditKinds' = auditKinds \cup {"timer"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

----------------------------------------------------------------------------
\* Reserve pool

ReserveAcquire(o, n) ==
    /\ up /\ resHeld[o] = 0
    /\ IF Mode = "overcapacity" THEN Free(resHeld, resExcl) >= 1 ELSE Free(resHeld, resExcl) >= n
    /\ resHeld' = [resHeld EXCEPT ![o] = n]
    /\ resSaid' = Free(resHeld', resExcl)
    /\ auditKinds' = auditKinds \cup {"reserve"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resExcl, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

ReserveAcquireExcl(o) ==
    /\ up /\ resHeld[o] = 0
    /\ (Used(resHeld, resExcl) = 0 \/ Mode = "overcapacity")
    /\ resHeld' = [resHeld EXCEPT ![o] = Capacity]
    /\ resExcl' = [resExcl EXCEPT ![o] = TRUE]
    /\ resSaid' = Free(resHeld', resExcl')
    /\ auditKinds' = auditKinds \cup {"reserve"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

ReserveRelease(o) ==
    /\ up /\ resHeld[o] > 0
    /\ resHeld' = [resHeld EXCEPT ![o] = 0]
    /\ resExcl' = [resExcl EXCEPT ![o] = FALSE]
    /\ resSaid' = Free(resHeld', resExcl')
    /\ auditKinds' = auditKinds \cup {"reserve"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

----------------------------------------------------------------------------
\* Owned ledger & time tick

OwnDeclare ==
    /\ up /\ ~ownActive
    /\ ownActive' = TRUE
    /\ auditKinds' = auditKinds \cup {"own"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ Audited

OwnRelease ==
    /\ up /\ ownActive
    /\ ownActive' = FALSE
    /\ auditKinds' = auditKinds \cup {"own"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

Tick ==
    /\ now < MaxNow /\ now' = now + 1
    /\ UNCHANGED <<up, restarts, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

----------------------------------------------------------------------------
\* Safe housekeeping

HousekeepStep(isSymlink) ==
    /\ up /\ isSymlink
    /\ auditKinds' = auditKinds \cup {"hk"}
    /\ IF Mode = "symlinkescape"
       THEN /\ faultHousekeepEscape' = TRUE
            /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                           timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                           faultUnwalled, faultAutoRestart, faultDroppedEnded, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
       ELSE UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                       timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                       faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink, faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars
    /\ UNCHANGED auditVars

\* Removing a candidate directory (Housekeeper::run): its intent record is written first, and a candidate whose record
\* cannot be written is kept.
HousekeepRemove ==
    /\ up
    /\ Audited
    /\ auditKinds' = auditKinds \cup {"hk"}
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink,
                   faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED chanVars

----------------------------------------------------------------------------
\* Draining a job's lent channels, and the walled child reading its plan

EngineDrain(i) ==
    /\ up /\ jobState \in {"running", "ended"}
    /\ i \in DrainIdx(jobChans) /\ EngineHolds(jobChans, i)
    /\ IF jobChans[i] = "wall-plan" /\ planLeft
       THEN /\ planLeft' = FALSE
            /\ faultPlanDrained' = TRUE
       ELSE UNCHANGED <<planLeft, faultPlanDrained>>
    /\ UNCHANGED <<jobChans>>
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink,
                   faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED auditVars

HelperReadsPlan ==
    /\ jobState = "running" /\ HasPlan(jobChans) /\ planLeft
    /\ planLeft' = FALSE
    /\ UNCHANGED <<jobChans, faultPlanDrained>>
    /\ UNCHANGED <<up, restarts, now, jobState, jobWalled, jobCommitted, jobsStarted, endedOwed, endedCarried, endedArrived,
                   timerKey, timerDue, timerLastAt, resHeld, resExcl, resSaid, ownActive, auditKinds,
                   faultUnwalled, faultAutoRestart, faultDroppedEnded, faultHousekeepEscape, faultAuditShrink,
                   faultLedgerDropped, faultTimerBurst>>
    /\ UNCHANGED auditVars

Next ==
    \/ BeginSpawn(TRUE) \/ BeginSpawn(FALSE) \/ FinishSpawn \/ SpawnJob(TRUE) \/ SpawnJob(FALSE) \/ JobExit \/ RetireJob \/ AutoRestartEnded
    \/ NoticeWrite \/ NoticePipe \/ NoticeConfirm
    \/ EngineStopCrash \/ EngineStart
    \/ \E t \in Timers, k \in Keys : PostTimer(t, k)
    \/ \E t \in Timers : DeliverTimer(t) \/ CancelTimer(t)
    \/ \E o \in Owners : (\E n \in 1..Capacity : ReserveAcquire(o, n)) \/ ReserveAcquireExcl(o) \/ ReserveRelease(o)
    \/ OwnDeclare \/ OwnRelease \/ Tick \/ HousekeepStep(TRUE) \/ HousekeepRemove
    \/ \E i \in 1..5 : EngineDrain(i)
    \/ HelperReadsPlan
    \/ AuditFails \/ AuditRecovers

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Safety invariants

TypeOK ==
    /\ up \in BOOLEAN /\ restarts \in 0..MaxRestarts /\ now \in 0..MaxNow
    /\ jobState \in {"none", "starting", "running", "ended"} /\ jobWalled \in BOOLEAN /\ jobCommitted \in BOOLEAN /\ jobsStarted \in 0..MaxJobs
    /\ endedOwed \in 0..MaxJobs /\ endedCarried \in BOOLEAN /\ endedArrived \in BOOLEAN
    /\ timerKey \in [Timers -> Keys \cup {0}] /\ timerDue \in [Timers -> 0..(MaxNow + 2)]
    /\ timerLastAt \in [Timers -> -1..MaxNow]
    /\ resHeld \in [Owners -> 0..Capacity] /\ resExcl \in [Owners -> BOOLEAN] /\ resSaid \in 0..Capacity
    /\ ownActive \in BOOLEAN
    /\ auditKinds \subseteq {"job", "timer", "reserve", "own", "hk", "restart"}
    /\ jobChans \in WalledLayouts \cup {UnwalledLayout, <<>>}
    /\ planLeft \in BOOLEAN /\ faultPlanDrained \in BOOLEAN
    /\ auditUp \in BOOLEAN /\ faultUnaudited \in BOOLEAN

ReserveWithinCapacity == SumOver(resHeld, Owners) <= Capacity
ReserveExclusiveAlone == \A o \in Owners : resExcl[o] => \A p \in Owners \ {o} : resHeld[p] = 0
ReserveSaidTrue == resSaid = Free(resHeld, resExcl)

TimerOnePerKey ==
    \A t, u \in Timers : t # u => ((timerDue[t] # 0 /\ timerDue[u] # 0) => timerKey[t] # timerKey[u])

EndedWorkNeverLost == ~faultDroppedEnded
NeverAutoRestart == ~faultAutoRestart
HousekeepNoEscape == ~faultHousekeepEscape
AllNonAdminJobsWalled == ~faultUnwalled
AuditAppendOnly == ~faultAuditShrink
LedgerNeverDroppedSilently == ~faultLedgerDropped
TimerNoBurst == ~faultTimerBurst
CommittedJobSurvivesRestart == (jobCommitted /\ up) => jobState # "none"
\* The engine never reads the wall plan: the walled child alone reads it, whole.
PlanNeverDrained == ~faultPlanDrained
\* Every stdout and stderr the job lends is drained, wherever it sits in the layout.
OutputsAllDrained == \A i \in 1..Len(jobChans) : jobChans[i] \in Outputs => i \in DrainIdx(jobChans)
\* An action that must be audited never happens without its record: it waits for the log, or is undone.
GuardedActionsAudited == ~faultUnaudited
=============================================================================
