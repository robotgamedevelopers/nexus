------------------------------- MODULE CoreHeld -------------------------------
(***************************************************************************)
(* nexus core, layer 5: held processes (core/held/held.h).                 *)
(*                                                                         *)
(* Held children (AI drivers, PTYs, helpers) are spawned by core with      *)
(* NEXUS_CORE_HELD in their environment and core-held stream handles, lent *)
(* to the active application server across connections, reclaimed across   *)
(* application swaps and crashes without killing any running child, stopped*)
(* and reaped at most once, retired cleanly to close all descriptors, and  *)
(* never re-adopted by raw stale PID after a core restart.                 *)
(*                                                                         *)
(* Mode "held" is the code. The reversed witnesses (witnesses/):           *)
(*   "killonswap"       app swap or disconnect kills held children         *)
(*                      (HeldSurviveSwap fails)                            *)
(*   "leakhandle"       child-end handles or retired handles stay open, or *)
(*                      duplicate lends leak (NoLeakedHandles fails)       *)
(*   "killreaped"       OS kill sent after reap when PID may be a stranger *)
(*                      (NoStrangerKilled fails)                           *)
(*   "stalepid"         persisted running PID from an earlier core epoch   *)
(*                      adopted without epoch/token check (NoStaleAdopt)   *)
(*   "lenddead"         dead child's descriptors lent without capturing    *)
(*                      and delivering ExitStatus (DeadLentHasStatus)      *)
(*   "allowheldinstall" core install permitted from inside a held child    *)
(*                      (InstallNeverFromHeld fails)                       *)
(*   "unverifiedorphan" crash-recovery orphan kill skips token check and   *)
(*                      kills a reused stranger PID (NoStrangerKilled)     *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Slots, Mode, MaxApps, MaxRestarts, MaxLives

ASSUME Mode \in {"held", "killonswap", "leakhandle", "partiallend", "killreaped", "stalepid", "lenddead", "allowheldinstall", "doubleexit", "unverifiedorphan"}

VARIABLES
    coreEpoch,        \* current core incarnation (starts at 1, increments on CoreRestart)
    appEpoch,         \* monotonic application server epoch (0..MaxApps)
    appConnected,     \* TRUE when an application server holds an active connection
    restarts,         \* core restarts so far (0..MaxRestarts)
    procState,        \* procState[c]: "none", "alive", "dead_unreaped", "exited", "retired", "stale", "lost"
    exitStatus,       \* exitStatus[c]: "none", "exit", "killed"
    exitDelivered,    \* exitDelivered[c]: current app epoch received exitStatus if dead
    exitNotices,      \* exitNotices[c]: exited notices sent for slot c in current app epoch (0..2)
    lentWasDead,      \* lentWasDead[c]: current lease was granted when child had already ended
    killed,           \* killed[c]: kill_group fired while child was alive
    reapCount,        \* reapCount[c]: times this life was reaped (at most once)
    pidOwner,         \* pidOwner[c]: "none", "ours", "stranger"
    orphanChecked,    \* orphanChecked[c]: TRUE after crash-recovery orphan check/kill ran for slot c
    coreHandles,      \* coreHandles[c]: 0 or 1 (whether core holds channel handle set open)
    childEndOpen,     \* childEndOpen[c]: whether spawn left child-side handle open in core
    lentEpoch,        \* lentEpoch[c]: appEpoch currently holding lent descriptors (0 = none)
    lentCopies,       \* lentCopies[c]: active copies lent in this epoch without reclaim
    recState,         \* recState[c]: persisted HeldTable state ("none","running","exited","retired","lost")
    recEpoch,         \* recEpoch[c]: persisted coreEpoch at spawn
    lives,            \* lives[c]: number of spawns in this slot
    killedBySwap,     \* witness flag: swap or disconnect killed an unstopped child
    strangerKilled,   \* witness flag: kill reached a PID owned by a stranger
    leakedHandle,     \* witness flag: duplicate lend or unclosed handle
    staleAdopted,     \* witness flag: stale PID from prior core epoch adopted as live
    installViolation  \* witness flag: core install succeeded from inside a held child

metaVars   == <<coreEpoch, appEpoch, appConnected, restarts>>
procVars   == <<procState, exitStatus, exitDelivered, exitNotices, lentWasDead, killed, reapCount, pidOwner, orphanChecked>>
handleVars == <<coreHandles, childEndOpen, lentEpoch, lentCopies>>
recVars    == <<recState, recEpoch, lives>>
faultVars  == <<killedBySwap, strangerKilled, leakedHandle, staleAdopted, installViolation>>
vars == <<metaVars, procVars, handleVars, recVars, faultVars>>

Init ==
    /\ coreEpoch = 1
    /\ appEpoch = 0
    /\ appConnected = FALSE
    /\ restarts = 0
    /\ procState = [c \in Slots |-> "none"]
    /\ exitStatus = [c \in Slots |-> "none"]
    /\ exitDelivered = [c \in Slots |-> FALSE]
    /\ exitNotices = [c \in Slots |-> 0]
    /\ lentWasDead = [c \in Slots |-> FALSE]
    /\ killed = [c \in Slots |-> FALSE]
    /\ reapCount = [c \in Slots |-> 0]
    /\ pidOwner = [c \in Slots |-> "none"]
    /\ orphanChecked = [c \in Slots |-> FALSE]
    /\ coreHandles = [c \in Slots |-> 0]
    /\ childEndOpen = [c \in Slots |-> FALSE]
    /\ lentEpoch = [c \in Slots |-> 0]
    /\ lentCopies = [c \in Slots |-> 0]
    /\ recState = [c \in Slots |-> "none"]
    /\ recEpoch = [c \in Slots |-> 0]
    /\ lives = [c \in Slots |-> 0]
    /\ killedBySwap = FALSE
    /\ strangerKilled = FALSE
    /\ leakedHandle = FALSE
    /\ staleAdopted = FALSE
    /\ installViolation = FALSE

----------------------------------------------------------------------------
\* Application server lifecycle: begin/swap and disconnect revoke active leases without killing held children.

AppBegin ==
    /\ appEpoch < MaxApps
    /\ appEpoch' = appEpoch + 1
    /\ appConnected' = TRUE
    /\ lentEpoch' = [c \in Slots |-> 0]
    /\ lentCopies' = [c \in Slots |-> 0]
    /\ exitDelivered' = [c \in Slots |-> FALSE]
    /\ exitNotices' = [c \in Slots |-> 0]
    /\ lentWasDead' = [c \in Slots |-> FALSE]
    /\ IF Mode = "killonswap" /\ (\E c \in Slots : procState[c] \in {"alive", "dead_unreaped"})
       THEN /\ killedBySwap' = TRUE
            /\ procState' = [c \in Slots |-> IF procState[c] \in {"alive", "dead_unreaped"} THEN "exited" ELSE procState[c]]
            /\ killed' = [c \in Slots |-> IF procState[c] = "alive" THEN TRUE ELSE killed[c]]
            /\ exitStatus' = [c \in Slots |-> IF procState[c] = "alive" THEN "killed"
                                              ELSE IF procState[c] = "dead_unreaped" THEN (IF killed[c] THEN "killed" ELSE "exit")
                                              ELSE exitStatus[c]]
            /\ reapCount' = [c \in Slots |-> IF procState[c] \in {"alive", "dead_unreaped"} THEN reapCount[c] + 1 ELSE reapCount[c]]
            /\ recState' = [c \in Slots |-> IF procState[c] \in {"alive", "dead_unreaped"} THEN "exited" ELSE recState[c]]
            /\ UNCHANGED <<coreEpoch, restarts, pidOwner, orphanChecked, coreHandles, childEndOpen, recEpoch, lives, strangerKilled, leakedHandle, staleAdopted, installViolation>>
       ELSE UNCHANGED <<coreEpoch, restarts, procState, exitStatus, killed, reapCount, pidOwner, orphanChecked, coreHandles, childEndOpen, recVars, faultVars>>

AppDisconnect ==
    /\ appConnected = TRUE
    /\ appConnected' = FALSE
    /\ lentEpoch' = [c \in Slots |-> 0]
    /\ lentCopies' = [c \in Slots |-> 0]
    /\ exitDelivered' = [c \in Slots |-> FALSE]
    /\ exitNotices' = [c \in Slots |-> 0]
    /\ lentWasDead' = [c \in Slots |-> FALSE]
    /\ IF Mode = "killonswap" /\ (\E c \in Slots : procState[c] \in {"alive", "dead_unreaped"})
       THEN /\ killedBySwap' = TRUE
            /\ procState' = [c \in Slots |-> IF procState[c] \in {"alive", "dead_unreaped"} THEN "exited" ELSE procState[c]]
            /\ killed' = [c \in Slots |-> IF procState[c] = "alive" THEN TRUE ELSE killed[c]]
            /\ exitStatus' = [c \in Slots |-> IF procState[c] = "alive" THEN "killed"
                                              ELSE IF procState[c] = "dead_unreaped" THEN (IF killed[c] THEN "killed" ELSE "exit")
                                              ELSE exitStatus[c]]
            /\ reapCount' = [c \in Slots |-> IF procState[c] \in {"alive", "dead_unreaped"} THEN reapCount[c] + 1 ELSE reapCount[c]]
            /\ recState' = [c \in Slots |-> IF procState[c] \in {"alive", "dead_unreaped"} THEN "exited" ELSE recState[c]]
            /\ UNCHANGED <<coreEpoch, appEpoch, restarts, pidOwner, orphanChecked, coreHandles, childEndOpen, recEpoch, lives, strangerKilled, leakedHandle, staleAdopted, installViolation>>
       ELSE UNCHANGED <<coreEpoch, appEpoch, restarts, procState, exitStatus, killed, reapCount, pidOwner, orphanChecked, coreHandles, childEndOpen, recVars, faultVars>>

----------------------------------------------------------------------------
\* Held process lifecycle.

Spawn(c) ==
    /\ appConnected = TRUE
    /\ procState[c] \in {"none", "retired", "lost"}
    /\ lives[c] < MaxLives
    /\ procState' = [procState EXCEPT ![c] = "alive"]
    /\ exitStatus' = [exitStatus EXCEPT ![c] = "none"]
    /\ exitDelivered' = [exitDelivered EXCEPT ![c] = FALSE]
    /\ exitNotices' = [exitNotices EXCEPT ![c] = 0]
    /\ lentWasDead' = [lentWasDead EXCEPT ![c] = FALSE]
    /\ killed' = [killed EXCEPT ![c] = FALSE]
    /\ reapCount' = [reapCount EXCEPT ![c] = 0]
    /\ pidOwner' = [pidOwner EXCEPT ![c] = "ours"]
    /\ orphanChecked' = [orphanChecked EXCEPT ![c] = FALSE]
    /\ coreHandles' = [coreHandles EXCEPT ![c] = 1]
    /\ childEndOpen' = [childEndOpen EXCEPT ![c] = (Mode = "leakhandle")]
    /\ lentEpoch' = [lentEpoch EXCEPT ![c] = 0]
    /\ lentCopies' = [lentCopies EXCEPT ![c] = 0]
    /\ recState' = [recState EXCEPT ![c] = "running"]
    /\ recEpoch' = [recEpoch EXCEPT ![c] = coreEpoch]
    /\ lives' = [lives EXCEPT ![c] = lives[c] + 1]
    /\ leakedHandle' = (leakedHandle \/ (Mode = "leakhandle"))
    /\ UNCHANGED <<metaVars, killedBySwap, strangerKilled, staleAdopted, installViolation>>

ChildExit(c) ==
    /\ procState[c] = "alive"
    /\ procState' = [procState EXCEPT ![c] = "dead_unreaped"]
    /\ UNCHANGED <<metaVars, exitStatus, exitDelivered, exitNotices, lentWasDead, killed, reapCount, pidOwner, orphanChecked, handleVars, recVars, faultVars>>

PollAlive(c) ==
    /\ procState[c] = "alive"
    /\ UNCHANGED vars

PollExited(c) ==
    /\ procState[c] = "dead_unreaped"
    /\ procState' = [procState EXCEPT ![c] = "exited"]
    /\ exitStatus' = [exitStatus EXCEPT ![c] = IF killed[c] THEN "killed" ELSE "exit"]
    /\ reapCount' = [reapCount EXCEPT ![c] = reapCount[c] + 1]
    /\ recState' = [recState EXCEPT ![c] = "exited"]
    /\ UNCHANGED <<metaVars, exitDelivered, exitNotices, lentWasDead, killed, pidOwner, orphanChecked, handleVars, recEpoch, lives, faultVars>>

DeliverExit(c) ==
    /\ appConnected = TRUE
    /\ procState[c] = "exited"
    /\ ~exitDelivered[c]
    /\ exitDelivered' = [exitDelivered EXCEPT ![c] = TRUE]
    /\ exitNotices' = [exitNotices EXCEPT ![c] = IF exitNotices[c] < 2 THEN exitNotices[c] + 1 ELSE 2]
    /\ UNCHANGED <<metaVars, procState, exitStatus, lentWasDead, killed, reapCount, pidOwner, orphanChecked, handleVars, recVars, faultVars>>

Lend(c) ==
    /\ appConnected = TRUE
    /\ coreHandles[c] = 1
    /\ procState[c] \in {"alive", "dead_unreaped", "exited"}
    /\ (lentEpoch[c] # appEpoch \/ Mode = "leakhandle")
    /\ IF Mode = "lenddead" /\ procState[c] \in {"dead_unreaped", "exited"}
       THEN \* Bug: lends handles for a dead child without polling/delivering its exit status.
            /\ lentWasDead' = [lentWasDead EXCEPT ![c] = TRUE]
            /\ lentEpoch' = [lentEpoch EXCEPT ![c] = appEpoch]
            /\ lentCopies' = [lentCopies EXCEPT ![c] = IF (lentEpoch[c] = appEpoch \/ lentCopies[c] > 0) /\ lentCopies[c] < 2 THEN lentCopies[c] + 1 ELSE IF lentCopies[c] >= 2 THEN 2 ELSE 1]
            /\ exitDelivered' = [exitDelivered EXCEPT ![c] = FALSE]
            /\ exitNotices' = [exitNotices EXCEPT ![c] = 0]
            /\ UNCHANGED <<metaVars, procState, exitStatus, killed, reapCount, pidOwner, orphanChecked, coreHandles, childEndOpen, recVars, faultVars>>
       ELSE
            /\ lentWasDead' = [lentWasDead EXCEPT ![c] = (procState[c] \in {"dead_unreaped", "exited"})]
            /\ IF procState[c] = "dead_unreaped"
               THEN /\ procState' = [procState EXCEPT ![c] = "exited"]
                    /\ exitStatus' = [exitStatus EXCEPT ![c] = IF killed[c] THEN "killed" ELSE "exit"]
                    /\ reapCount' = [reapCount EXCEPT ![c] = reapCount[c] + 1]
                    /\ recState' = [recState EXCEPT ![c] = "exited"]
                    /\ exitDelivered' = [exitDelivered EXCEPT ![c] = TRUE]
                    /\ exitNotices' = [exitNotices EXCEPT ![c] = IF exitNotices[c] < 2 THEN exitNotices[c] + 1 ELSE 2]
               ELSE /\ exitDelivered' = [exitDelivered EXCEPT ![c] = (procState[c] = "exited" \/ exitDelivered[c])]
                    /\ exitNotices' = [exitNotices EXCEPT ![c] =
                         IF procState[c] = "exited" /\ (~exitDelivered[c] \/ Mode = "doubleexit")
                         THEN (IF exitNotices[c] < 2 THEN exitNotices[c] + 1 ELSE 2)
                         ELSE exitNotices[c]]
                    /\ UNCHANGED <<procState, exitStatus, reapCount, recState>>
            /\ lentEpoch' = [lentEpoch EXCEPT ![c] = appEpoch]
            /\ lentCopies' = [lentCopies EXCEPT ![c] = IF lentEpoch[c] = appEpoch THEN lentCopies[c] + 1 ELSE 1]
            /\ leakedHandle' = (leakedHandle \/ (lentEpoch[c] = appEpoch /\ Mode = "leakhandle"))
            /\ UNCHANGED <<metaVars, killed, pidOwner, orphanChecked, coreHandles, childEndOpen, recEpoch, lives, killedBySwap, strangerKilled, staleAdopted, installViolation>>

LendRefused(c) ==
    /\ appConnected = TRUE
    /\ Mode # "leakhandle"
    /\ (procState[c] \in {"none", "retired", "stale", "lost"} \/ coreHandles[c] = 0 \/ lentEpoch[c] = appEpoch)
    /\ UNCHANGED vars

PartialLendFail(c) ==
    /\ appConnected = TRUE
    /\ coreHandles[c] = 1
    /\ procState[c] \in {"alive", "dead_unreaped", "exited"}
    /\ lentEpoch[c] # appEpoch
    /\ lentCopies' = [lentCopies EXCEPT ![c] = IF lentCopies[c] < 2 THEN lentCopies[c] + 1 ELSE 2]
    /\ lentEpoch' = [lentEpoch EXCEPT ![c] = IF Mode = "partiallend" THEN lentEpoch[c] ELSE appEpoch]
    /\ UNCHANGED <<metaVars, procVars, coreHandles, childEndOpen, recVars, faultVars>>

Reclaim(c) ==
    /\ appConnected = TRUE
    /\ procState[c] \in {"alive", "dead_unreaped", "exited"}
    /\ lentEpoch[c] = appEpoch
    /\ lentEpoch' = [lentEpoch EXCEPT ![c] = 0]
    /\ lentCopies' = [lentCopies EXCEPT ![c] = 0]
    /\ exitDelivered' = [exitDelivered EXCEPT ![c] = FALSE]
    /\ exitNotices' = [exitNotices EXCEPT ![c] = 0]
    /\ lentWasDead' = [lentWasDead EXCEPT ![c] = FALSE]
    /\ UNCHANGED <<metaVars, procState, exitStatus, killed, reapCount, pidOwner, orphanChecked, coreHandles, childEndOpen, recVars, faultVars>>

Stop(c) ==
    /\ procState[c] \in {"alive", "dead_unreaped"}
    /\ procState' = [procState EXCEPT ![c] = "exited"]
    /\ killed' = [killed EXCEPT ![c] = (procState[c] = "alive")]
    /\ exitStatus' = [exitStatus EXCEPT ![c] = IF procState[c] = "alive" THEN "killed" ELSE "exit"]
    /\ reapCount' = [reapCount EXCEPT ![c] = reapCount[c] + 1]
    /\ recState' = [recState EXCEPT ![c] = "exited"]
    /\ strangerKilled' = (strangerKilled \/ (pidOwner[c] = "stranger"))
    /\ UNCHANGED <<metaVars, exitDelivered, exitNotices, lentWasDead, pidOwner, orphanChecked, handleVars, recEpoch, lives, killedBySwap, leakedHandle, staleAdopted, installViolation>>

StopRefused(c) ==
    /\ Mode # "killreaped"
    /\ procState[c] \in {"exited", "retired", "stale", "lost"}
    /\ UNCHANGED vars

KillReaped(c) ==
    /\ Mode = "killreaped"
    /\ procState[c] \in {"exited", "retired"}
    /\ strangerKilled' = (strangerKilled \/ (pidOwner[c] = "stranger"))
    /\ UNCHANGED <<metaVars, procVars, handleVars, recVars, killedBySwap, leakedHandle, staleAdopted, installViolation>>

Retire(c) ==
    /\ procState[c] \in {"exited", "lost"}
    /\ IF Mode = "leakhandle"
       THEN /\ procState' = [procState EXCEPT ![c] = "retired"]
            /\ leakedHandle' = TRUE
            /\ UNCHANGED <<metaVars, exitStatus, exitDelivered, exitNotices, lentWasDead, killed, reapCount, pidOwner, orphanChecked, coreHandles, childEndOpen, lentEpoch, lentCopies, recVars, killedBySwap, strangerKilled, staleAdopted, installViolation>>
       ELSE /\ procState' = [procState EXCEPT ![c] = "retired"]
            /\ coreHandles' = [coreHandles EXCEPT ![c] = 0]
            /\ lentEpoch' = [lentEpoch EXCEPT ![c] = 0]
            /\ lentCopies' = [lentCopies EXCEPT ![c] = 0]
            /\ exitDelivered' = [exitDelivered EXCEPT ![c] = FALSE]
            /\ exitNotices' = [exitNotices EXCEPT ![c] = 0]
            /\ lentWasDead' = [lentWasDead EXCEPT ![c] = FALSE]
            /\ recState' = [recState EXCEPT ![c] = "retired"]
            /\ UNCHANGED <<metaVars, exitStatus, killed, reapCount, pidOwner, orphanChecked, childEndOpen, recEpoch, lives, faultVars>>

PidReused(c) ==
    /\ procState[c] \in {"exited", "retired", "stale", "lost"}
    /\ pidOwner[c] # "stranger"
    /\ pidOwner' = [pidOwner EXCEPT ![c] = "stranger"]
    /\ UNCHANGED <<metaVars, procState, exitStatus, exitDelivered, exitNotices, lentWasDead, killed, reapCount, orphanChecked, handleVars, recVars, faultVars>>

----------------------------------------------------------------------------
\* Core restart and persisted HeldTable reconciliation.

CoreRestart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ coreEpoch' = coreEpoch + 1
    /\ appEpoch' = 0
    /\ appConnected' = FALSE
    /\ procState' = [c \in Slots |->
           IF procState[c] \in {"alive", "dead_unreaped", "stale"} THEN "stale"
           ELSE IF procState[c] = "retired" THEN "none" ELSE procState[c]]
    /\ exitStatus' = [c \in Slots |-> IF procState[c] = "retired" THEN "none" ELSE exitStatus[c]]
    /\ recState' = [c \in Slots |-> IF recState[c] = "retired" THEN "none" ELSE recState[c]]
    /\ coreHandles' = [c \in Slots |-> 0]
    /\ childEndOpen' = [c \in Slots |-> FALSE]
    /\ lentEpoch' = [c \in Slots |-> 0]
    /\ lentCopies' = [c \in Slots |-> 0]
    /\ exitDelivered' = [c \in Slots |-> FALSE]
    /\ exitNotices' = [c \in Slots |-> 0]
    /\ lentWasDead' = [c \in Slots |-> FALSE]
    /\ orphanChecked' = [c \in Slots |-> FALSE]
    /\ UNCHANGED <<killed, reapCount, pidOwner, recEpoch, lives, faultVars>>

KillOrphan(c) ==
    /\ procState[c] = "stale"
    /\ recState[c] = "running"
    /\ ~orphanChecked[c]
    /\ orphanChecked' = [orphanChecked EXCEPT ![c] = TRUE]
    /\ IF Mode = "unverifiedorphan"
       THEN \* Bug: crash-recovery orphan kill skips token verification and signals a reused stranger PID.
            /\ strangerKilled' = (strangerKilled \/ (pidOwner[c] = "stranger"))
            /\ killed' = [killed EXCEPT ![c] = IF pidOwner[c] = "ours" THEN TRUE ELSE killed[c]]
            /\ pidOwner' = [pidOwner EXCEPT ![c] = IF pidOwner[c] = "ours" THEN "none" ELSE pidOwner[c]]
       ELSE \* Token-verified orphan kill (held.cpp:221): kills only if token/start-time matches ("ours"),
            \* leaving stranger processes untouched.
            /\ IF pidOwner[c] = "ours"
               THEN /\ killed' = [killed EXCEPT ![c] = TRUE]
                    /\ pidOwner' = [pidOwner EXCEPT ![c] = "none"]
               ELSE UNCHANGED <<killed, pidOwner>>
            /\ UNCHANGED strangerKilled
    /\ UNCHANGED <<metaVars, procState, exitStatus, exitDelivered, exitNotices, lentWasDead, reapCount, handleVars, recVars, killedBySwap, leakedHandle, staleAdopted, installViolation>>

Reconcile(c) ==
    /\ procState[c] = "stale"
    /\ IF Mode = "stalepid" /\ recState[c] = "running"
       THEN \* Bug: adopts stale persisted PID from earlier coreEpoch without verifying epoch/token.
            /\ procState' = [procState EXCEPT ![c] = "alive"]
            /\ staleAdopted' = TRUE
            /\ UNCHANGED <<metaVars, exitStatus, exitDelivered, exitNotices, lentWasDead, killed, reapCount, pidOwner, orphanChecked, handleVars, recVars, killedBySwap, strangerKilled, leakedHandle, installViolation>>
       ELSE /\ procState' = [procState EXCEPT ![c] = "lost"]
            /\ recState' = [recState EXCEPT ![c] = "lost"]
            /\ IF recState[c] = "running" /\ ~orphanChecked[c]
               THEN /\ orphanChecked' = [orphanChecked EXCEPT ![c] = TRUE]
                    /\ IF Mode = "unverifiedorphan"
                       THEN /\ strangerKilled' = (strangerKilled \/ (pidOwner[c] = "stranger"))
                            /\ killed' = [killed EXCEPT ![c] = IF pidOwner[c] = "ours" THEN TRUE ELSE killed[c]]
                            /\ pidOwner' = [pidOwner EXCEPT ![c] = IF pidOwner[c] = "ours" THEN "none" ELSE pidOwner[c]]
                       ELSE /\ IF pidOwner[c] = "ours"
                               THEN /\ killed' = [killed EXCEPT ![c] = TRUE]
                                    /\ pidOwner' = [pidOwner EXCEPT ![c] = "none"]
                               ELSE UNCHANGED <<killed, pidOwner>>
                            /\ UNCHANGED strangerKilled
                    /\ UNCHANGED <<metaVars, exitStatus, exitDelivered, exitNotices, lentWasDead, reapCount, handleVars, recEpoch, lives, killedBySwap, leakedHandle, staleAdopted, installViolation>>
               ELSE UNCHANGED <<metaVars, exitStatus, exitDelivered, exitNotices, lentWasDead, killed, reapCount, pidOwner, orphanChecked, handleVars, recEpoch, lives, faultVars>>

----------------------------------------------------------------------------
\* Open Question 4: `core install` origin check.

CoreInstallOutside == UNCHANGED vars

CoreInstallFromHeld(c) ==
    /\ procState[c] = "alive"
    /\ IF Mode = "allowheldinstall"
       THEN /\ installViolation' = TRUE
            /\ UNCHANGED <<metaVars, procVars, handleVars, recVars, killedBySwap, strangerKilled, leakedHandle, staleAdopted>>
       ELSE UNCHANGED vars

Next ==
    \/ AppBegin \/ AppDisconnect \/ CoreRestart \/ CoreInstallOutside
    \/ \E c \in Slots :
        \/ Spawn(c) \/ ChildExit(c) \/ PollAlive(c) \/ PollExited(c)
        \/ DeliverExit(c) \/ Lend(c) \/ LendRefused(c) \/ PartialLendFail(c) \/ Reclaim(c)
        \/ Stop(c) \/ StopRefused(c) \/ KillReaped(c) \/ Retire(c)
        \/ PidReused(c) \/ KillOrphan(c) \/ Reconcile(c) \/ CoreInstallFromHeld(c)

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------

TypeOK ==
    /\ coreEpoch \in 1..(MaxRestarts + 1)
    /\ appEpoch \in 0..MaxApps
    /\ appConnected \in BOOLEAN
    /\ restarts \in 0..MaxRestarts
    /\ procState \in [Slots -> {"none", "alive", "dead_unreaped", "exited", "retired", "stale", "lost"}]
    /\ exitStatus \in [Slots -> {"none", "exit", "killed"}]
    /\ exitDelivered \in [Slots -> BOOLEAN]
    /\ exitNotices \in [Slots -> 0..2]
    /\ lentWasDead \in [Slots -> BOOLEAN]
    /\ killed \in [Slots -> BOOLEAN]
    /\ reapCount \in [Slots -> 0..2]
    /\ pidOwner \in [Slots -> {"none", "ours", "stranger"}]
    /\ orphanChecked \in [Slots -> BOOLEAN]
    /\ coreHandles \in [Slots -> 0..1]
    /\ childEndOpen \in [Slots -> BOOLEAN]
    /\ lentEpoch \in [Slots -> 0..MaxApps]
    /\ lentCopies \in [Slots -> 0..2]
    /\ recState \in [Slots -> {"none", "running", "exited", "retired", "lost"}]
    /\ recEpoch \in [Slots -> 0..(MaxRestarts + 1)]
    /\ lives \in [Slots -> 0..MaxLives]
    /\ killedBySwap \in BOOLEAN /\ strangerKilled \in BOOLEAN
    /\ leakedHandle \in BOOLEAN /\ staleAdopted \in BOOLEAN /\ installViolation \in BOOLEAN

HeldSurviveSwap == ~killedBySwap

NoLeakedHandles ==
    /\ ~leakedHandle
    /\ \A c \in Slots :
        /\ ~childEndOpen[c]
        /\ (procState[c] \in {"none", "retired", "lost"} => coreHandles[c] = 0)
        /\ lentCopies[c] <= 1

NoStrangerKilled == ~strangerKilled

NoStaleAdopt ==
    /\ ~staleAdopted
    /\ \A c \in Slots : procState[c] = "alive" => (recEpoch[c] = coreEpoch /\ pidOwner[c] = "ours")

DeadLentHasStatus ==
    \A c \in Slots : lentWasDead[c] => (procState[c] = "exited" /\ exitDelivered[c])

StatusOnce == \A c \in Slots : reapCount[c] <= 1

InstallNeverFromHeld == ~installViolation

AtMostOneExitPerEpoch == \A c \in Slots : exitNotices[c] <= 1
=============================================================================
