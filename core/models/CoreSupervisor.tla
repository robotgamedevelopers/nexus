---------------------------- MODULE CoreSupervisor ----------------------------
(***************************************************************************)
(* nexus core, layer 7: application supervisor (core/supervisor/).         *)
(* Paired (server, window) swap state machine with Core.schema versioning, *)
(* durable placement & shun list, frame-boundary presentation switches,    *)
(* 2-minute warm probation with old pair idle on its last surface,         *)
(* automatic rollback on check/version/surface/crash/heartbeat failure,    *)
(* held-process & connection preservation, and crash-loop transition to    *)
(* Rescue mode.                                                            *)
(*                                                                         *)
(* Mode "supervisor" is the code. Reversed witnesses (witnesses/):         *)
(*   "earlygood"           promotes candidate into lastGood at switch      *)
(*                         before probation completes (LastGoodPromoted)   *)
(*   "noswitchframe"       presents candidate before its first surface     *)
(*                         frame is ready (SurfaceBeforePresent)           *)
(*   "noshun"              forgets to shun failed candidates               *)
(*                         (FailedBuildsShunned)                           *)
(*   "badversion"          accepts incompatible Core.schema version        *)
(*                         (ActiveVersionCompat)                           *)
(*   "noheartbeatrollback" ignores stalled heartbeats during probation     *)
(*                         (ProbationSettles)                              *)
(*   "norescue"            restarts crash-looping lastGood past CrashLimit *)
(*                         instead of entering Rescue (RescueBounds)       *)
(*   "noplacesync"         writes durable pointer before dir sync          *)
(*                         (PlacedValid)                                   *)
(*   "killnoreap"          shuns failed candidate without reaping it first *)
(*                         (ShunnedNotAlive)                               *)
(*   "clobberunreadable"   overwrites an unreadable L3 record with Rescue   *)
(*                         (NoClobberUnreadable)                           *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Apps, Mode, CrashLimit, MaxWorldCrashes

ASSUME Mode \in {
    "supervisor", "earlygood", "noswitchframe", "noshun",
    "badversion", "noheartbeatrollback", "norescue", "noplacesync", "killnoreap",
    "clobberunreadable"
}

None == 0
First == CHOOSE a \in Apps : \A b \in Apps : a <= b

VARIABLES
    placedMem,         \* apps visible under apps/<hash>/
    placedDisk,        \* apps durably flushed under apps/<hash>/
    lastGood,          \* persisted L3 last_good build
    promoted,          \* builds that legitimately completed probation (plus First)
    probation,         \* persisted L3 probation build (or None)
    shun,              \* persisted L3 shun set
    failed,            \* builds that failed any check or probation
    phase,             \* supervisor phase
    active,            \* "lg", "cand", or "none" (presented + receiving input)
    presentedSurface,  \* build whose surface is currently presented
    cand,              \* candidate build id (or None)
    candCompat,        \* whether candidate speaks compatible Core.schema
    candHello,         \* whether candidate hello was accepted
    candSelfCheck,     \* "none", "ok", "fail"
    candReady,         \* whether both server & window signaled ready
    candHasSurface,    \* whether candidate rendered first GPU surface frame
    candAlive,         \* whether candidate pair processes are running
    liveCands,         \* un-reaped candidate builds
    candHbOk,          \* whether candidate heartbeat is fresh during probation
    probReady,         \* whether 2-minute probation timer elapsed
    lgAlive,           \* whether lastGood pair is running (active or idle)
    lgReadyToPresent,  \* whether restarting lastGood passed check + first surface
    lgCrashes,         \* recent lastGood crash count
    swapFromRunning,   \* whether the active swap began while lastGood was running
    connUp,            \* core connection alive
    heldAlive,         \* held processes alive in core L5
    recordUnreadable,  \* persisted L3 record is unreadable/corrupt on disk
    clobberedUnreadable, \* ghost: unreadable L3 record was overwritten on disk
    crashes            \* world power losses so far

vars == <<
    placedMem, placedDisk, lastGood, promoted, probation, shun, failed,
    phase, active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
    candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
    lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
>>

ResetCand ==
    /\ cand' = None
    /\ candCompat' = TRUE
    /\ candHello' = FALSE
    /\ candSelfCheck' = "none"
    /\ candReady' = FALSE
    /\ candHasSurface' = FALSE
    /\ candAlive' = FALSE
    /\ candHbOk' = TRUE
    /\ probReady' = FALSE
    /\ swapFromRunning' = FALSE

Init ==
    /\ placedMem = {First}
    /\ placedDisk = {First}
    /\ lastGood = First
    /\ promoted = {First}
    /\ probation = None
    /\ shun = {}
    /\ failed = {}
    /\ phase = "running"
    /\ active = "lg"
    /\ presentedSurface = First
    /\ cand = None
    /\ candCompat = TRUE
    /\ candHello = FALSE
    /\ candSelfCheck = "none"
    /\ candReady = FALSE
    /\ candHasSurface = FALSE
    /\ candAlive = FALSE
    /\ liveCands = {}
    /\ candHbOk = TRUE
    /\ probReady = FALSE
    /\ lgAlive = TRUE
    /\ lgReadyToPresent = FALSE
    /\ lgCrashes = 0
    /\ swapFromRunning = FALSE
    /\ connUp = TRUE
    /\ heldAlive = TRUE
    /\ recordUnreadable = FALSE
    /\ clobberedUnreadable = FALSE
    /\ crashes = 0

----------------------------------------------------------------------------
\* Step 1: Place (does NOT run or reload running app).
Place(a) ==
    /\ a \notin placedMem
    /\ a \notin shun
    /\ placedMem' = placedMem \cup {a}
    /\ placedDisk' = IF Mode = "noplacesync" THEN placedDisk ELSE placedDisk \cup {a}
    /\ UNCHANGED <<
        lastGood, promoted, probation, shun, failed, phase, active, presentedSurface,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, lgAlive, lgReadyToPresent,
        lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

FlushPlace ==
    /\ placedDisk # placedMem
    /\ placedDisk' = placedMem
    /\ UNCHANGED <<
        placedMem, lastGood, promoted, probation, shun, failed, phase, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

----------------------------------------------------------------------------
\* Step 2: Start beside (lastGood stays running & presented).
StartSwap(a) ==
    /\ ~recordUnreadable
    /\ phase \in {"running", "rescue"}
    /\ a \in placedMem
    /\ a \notin shun
    /\ a # lastGood
    /\ probation' = a
    /\ cand' = a
    /\ phase' = "checking"
    /\ candCompat' = TRUE
    /\ candHello' = FALSE
    /\ candSelfCheck' = "none"
    /\ candReady' = FALSE
    /\ candHasSurface' = FALSE
    /\ candAlive' = TRUE
    /\ liveCands' = liveCands \cup {a}
    /\ candHbOk' = TRUE
    /\ probReady' = FALSE
    /\ swapFromRunning' = lgAlive
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, shun, failed, active,
        presentedSurface, lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

----------------------------------------------------------------------------
\* Step 3: Check (hello version, self-check, ready, first surface, or fail/timeout).
FailCheck ==
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = IF Mode = "killnoreap" THEN liveCands ELSE liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE "rescue"
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandHelloPass ==
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHello
    /\ candCompat' = TRUE
    /\ candHello' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandHelloAcceptBad ==
    /\ Mode = "badversion"
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHello
    /\ candCompat' = FALSE
    /\ candHello' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandHelloReject ==
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHello
    /\ Mode # "badversion"
    /\ FailCheck

CandSelfCheckPass ==
    /\ phase = "checking"
    /\ candAlive
    /\ candSelfCheck = "none"
    /\ candSelfCheck' = "ok"
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandSelfCheckFail ==
    /\ phase = "checking"
    /\ candAlive
    /\ candSelfCheck = "none"
    /\ FailCheck

CandBecomeReady ==
    /\ phase = "checking"
    /\ candAlive
    /\ ~candReady
    /\ candReady' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandRenderSurface ==
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHasSurface
    /\ candHasSurface' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandCrashAtCheck ==
    /\ phase = "checking"
    /\ candAlive
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE "rescue"
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

TimeoutAtCheck ==
    /\ phase = "checking"
    /\ ~(candHello /\ candSelfCheck = "ok" /\ candReady /\ candHasSurface)
    /\ FailCheck

FinishCheck ==
    /\ phase = "checking"
    /\ candAlive
    /\ candHello
    /\ candSelfCheck = "ok"
    /\ candReady
    /\ candHasSurface \/ Mode = "noswitchframe"
    /\ phase' = "readytoswitch"
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

----------------------------------------------------------------------------
\* Step 4: Switch at frame boundary.
FrameSwitch ==
    /\ phase = "readytoswitch"
    /\ candAlive
    /\ active' = "cand"
    /\ presentedSurface' = cand
    /\ phase' = "probation"
    /\ lastGood' = IF Mode = "earlygood" THEN cand ELSE lastGood
    /\ UNCHANGED <<
        placedMem, placedDisk, promoted, probation, shun, failed, cand, candCompat,
        candHello, candSelfCheck, candReady, candHasSurface, candAlive, liveCands,
        candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandCrashBeforeSwitch ==
    /\ phase = "readytoswitch"
    /\ candAlive
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE "rescue"
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

----------------------------------------------------------------------------
\* Step 5 & 6: Probation (2 minutes warm) and Promotion / Automatic Rollback.
ProbationAdvance ==
    /\ phase = "probation"
    /\ candAlive
    /\ candHbOk
    /\ ~probReady
    /\ probReady' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

Promote ==
    /\ phase = "probation"
    /\ candAlive
    /\ candHbOk
    /\ probReady
    /\ lastGood' = cand
    /\ promoted' = promoted \cup {cand}
    /\ probation' = None
    /\ active' = "lg"
    /\ presentedSurface' = cand
    /\ liveCands' = liveCands \ {cand}
    /\ lgAlive' = TRUE
    /\ lgCrashes' = 0
    /\ phase' = "running"
    /\ ResetCand
    /\ UNCHANGED <<placedMem, placedDisk, shun, failed, lgReadyToPresent, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes>>

CandCrashProbation ==
    /\ phase = "probation"
    /\ candAlive
    /\ candAlive' = FALSE
    /\ liveCands' = liveCands \ {cand}
    /\ phase' = "rollbackpending"
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes,
        swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

CandHbStall ==
    /\ phase = "probation"
    /\ candAlive
    /\ candHbOk
    /\ candHbOk' = FALSE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

ProbationHbTimeout ==
    /\ phase = "probation"
    /\ ~candHbOk
    /\ Mode # "noheartbeatrollback"
    /\ candAlive' = FALSE
    /\ liveCands' = IF Mode = "killnoreap" THEN liveCands ELSE liveCands \ {cand}
    /\ phase' = "rollbackpending"
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes,
        swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

FrameRollback ==
    /\ phase = "rollbackpending"
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ probation' = None
    /\ ResetCand
    /\ IF lgAlive
         THEN /\ active' = "lg"
              /\ presentedSurface' = lastGood
              /\ phase' = "running"
              /\ UNCHANGED <<lgCrashes, lgReadyToPresent>>
         ELSE IF ~swapFromRunning \/ lastGood = None
                THEN /\ active' = "none"
                     /\ presentedSurface' = None
                     /\ phase' = "rescue"
                     /\ UNCHANGED <<lgCrashes, lgReadyToPresent>>
                ELSE IF lgCrashes + 1 < CrashLimit \/ Mode = "norescue"
                       THEN /\ lgCrashes' = IF lgCrashes < CrashLimit THEN lgCrashes + 1 ELSE lgCrashes
                            /\ active' = "none"
                            /\ presentedSurface' = presentedSurface
                            /\ phase' = "restarting"
                            /\ lgReadyToPresent' = FALSE
                       ELSE /\ lgCrashes' = CrashLimit
                            /\ active' = "none"
                            /\ presentedSurface' = None
                            /\ phase' = "rescue"
                            /\ UNCHANGED lgReadyToPresent
    /\ UNCHANGED <<placedMem, placedDisk, lastGood, promoted, liveCands, lgAlive, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes>>

LastGoodIdleCrash ==
    /\ phase \in {"checking", "readytoswitch", "probation", "rollbackpending"}
    /\ lgAlive
    /\ lgAlive' = FALSE
    /\ active' = IF active = "lg" THEN "none" ELSE active
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

----------------------------------------------------------------------------
\* Post-probation crashes, restarts, and crash-loop -> Rescue.
RunningLgCrash ==
    /\ phase = "running"
    /\ lgAlive
    /\ lgAlive' = FALSE
    /\ active' = "none"
    /\ IF lgCrashes + 1 < CrashLimit \/ Mode = "norescue"
         THEN /\ lgCrashes' = IF lgCrashes < CrashLimit THEN lgCrashes + 1 ELSE lgCrashes
              /\ phase' = "restarting"
              /\ lgReadyToPresent' = FALSE
              /\ UNCHANGED presentedSurface
         ELSE /\ lgCrashes' = CrashLimit
              /\ phase' = "rescue"
              /\ presentedSurface' = None
              /\ UNCHANGED lgReadyToPresent
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

RestartLgReady ==
    /\ phase = "restarting"
    /\ ~lgReadyToPresent
    /\ lgAlive' = TRUE
    /\ lgReadyToPresent' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgCrashes, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

FrameRestartPresent ==
    /\ phase = "restarting"
    /\ lgReadyToPresent
    /\ lgAlive
    /\ active' = "lg"
    /\ presentedSurface' = lastGood
    /\ phase' = "running"
    /\ lgReadyToPresent' = FALSE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, lgAlive, lgCrashes,
        swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

RestartLgFail ==
    /\ phase = "restarting"
    /\ lgAlive' = FALSE
    /\ lgReadyToPresent' = FALSE
    /\ IF lgCrashes + 1 < CrashLimit \/ Mode = "norescue"
         THEN /\ lgCrashes' = IF lgCrashes < CrashLimit THEN lgCrashes + 1 ELSE lgCrashes
              /\ phase' = "restarting"
              /\ UNCHANGED presentedSurface
         ELSE /\ lgCrashes' = CrashLimit
              /\ phase' = "rescue"
              /\ presentedSurface' = None
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, active,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes
       >>

----------------------------------------------------------------------------
\* Power loss recovery & steady state.
PowerLoss ==
    /\ crashes < MaxWorldCrashes
    /\ crashes' = crashes + 1
    /\ placedMem' = placedDisk
    /\ liveCands' = {}
    /\ lgAlive' = FALSE
    /\ lgReadyToPresent' = FALSE
    /\ lgCrashes' = 0
    /\ active' = "none"
    /\ presentedSurface' = None
    /\ IF ~recordUnreadable /\ probation # None
         THEN /\ failed' = failed \cup {probation}
              /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {probation}
              /\ probation' = None
         ELSE /\ UNCHANGED <<failed, shun, probation>>
    /\ ResetCand
    /\ IF ~recordUnreadable /\ lastGood \in placedDisk
         THEN phase' = "restarting"
         ELSE phase' = "rescue"
    /\ UNCHANGED <<placedDisk, lastGood, promoted, connUp, heldAlive, recordUnreadable, clobberedUnreadable>>

StartUnreadable ==
    /\ ~recordUnreadable
    /\ crashes < MaxWorldCrashes
    /\ phase \in {"running", "rescue"}
    /\ crashes' = crashes + 1
    /\ placedMem' = placedDisk
    /\ liveCands' = {}
    /\ lgAlive' = FALSE
    /\ lgReadyToPresent' = FALSE
    /\ lgCrashes' = 0
    /\ active' = "none"
    /\ presentedSurface' = None
    /\ phase' = "rescue"
    /\ ResetCand
    /\ IF Mode = "clobberunreadable"
         THEN /\ clobberedUnreadable' = TRUE
              /\ recordUnreadable' = FALSE
              /\ lastGood' = None
              /\ shun' = {}
              /\ probation' = None
         ELSE /\ clobberedUnreadable' = FALSE
              /\ recordUnreadable' = TRUE
              /\ UNCHANGED <<lastGood, shun, probation>>
    /\ UNCHANGED <<placedDisk, promoted, failed, connUp, heldAlive>>

RecoverUnreadable ==
    /\ recordUnreadable
    /\ recordUnreadable' = FALSE
    /\ clobberedUnreadable' = FALSE
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, crashes
       >>

SteadyStep ==
    /\ phase \in {"running", "rescue"}
    /\ UNCHANGED vars

Next ==
    \/ \E a \in Apps : Place(a) \/ StartSwap(a)
    \/ FlushPlace
    \/ CandHelloPass \/ CandHelloAcceptBad \/ CandHelloReject \/ CandSelfCheckPass \/ CandSelfCheckFail
    \/ CandBecomeReady \/ CandRenderSurface \/ CandCrashAtCheck \/ TimeoutAtCheck \/ FinishCheck
    \/ FrameSwitch \/ CandCrashBeforeSwitch
    \/ ProbationAdvance \/ Promote \/ CandCrashProbation \/ CandHbStall
    \/ ProbationHbTimeout \/ FrameRollback \/ LastGoodIdleCrash
    \/ RunningLgCrash \/ RestartLgReady \/ FrameRestartPresent \/ RestartLgFail
    \/ PowerLoss \/ StartUnreadable \/ RecoverUnreadable \/ SteadyStep

Fairness ==
    /\ WF_vars(FlushPlace)
    /\ WF_vars(CandHelloReject)
    /\ WF_vars(TimeoutAtCheck)
    /\ WF_vars(FinishCheck)
    /\ WF_vars(FrameSwitch)
    /\ WF_vars(ProbationAdvance)
    /\ WF_vars(Promote)
    /\ WF_vars(ProbationHbTimeout)
    /\ WF_vars(FrameRollback)
    /\ WF_vars(RestartLgReady)
    /\ WF_vars(FrameRestartPresent)
    /\ WF_vars(RestartLgFail)

Spec == Init /\ [][Next]_vars /\ Fairness

----------------------------------------------------------------------------
\* Properties & Reversed Witness Invariants

TypeOK ==
    /\ placedDisk \subseteq placedMem /\ placedMem \subseteq Apps
    /\ lastGood \in Apps \cup {None}
    /\ promoted \subseteq Apps
    /\ probation \in Apps \cup {None}
    /\ shun \subseteq Apps /\ failed \subseteq Apps
    /\ phase \in {"running", "checking", "readytoswitch", "probation", "rollbackpending", "restarting", "rescue"}
    /\ active \in {"lg", "cand", "none"}
    /\ presentedSurface \in Apps \cup {None}
    /\ cand \in Apps \cup {None}
    /\ candCompat \in BOOLEAN /\ candHello \in BOOLEAN
    /\ candSelfCheck \in {"none", "ok", "fail"}
    /\ candReady \in BOOLEAN /\ candHasSurface \in BOOLEAN
    /\ candAlive \in BOOLEAN /\ liveCands \subseteq Apps
    /\ candHbOk \in BOOLEAN /\ probReady \in BOOLEAN
    /\ lgAlive \in BOOLEAN /\ lgReadyToPresent \in BOOLEAN
    /\ lgCrashes \in 0..CrashLimit
    /\ swapFromRunning \in BOOLEAN
    /\ connUp \in BOOLEAN /\ heldAlive \in BOOLEAN
    /\ recordUnreadable \in BOOLEAN /\ clobberedUnreadable \in BOOLEAN
    /\ crashes \in 0..MaxWorldCrashes

PlacedValid ==
    /\ (lastGood # None => lastGood \in placedDisk)
    /\ (probation # None => probation \in placedDisk)

LastGoodPromoted ==
    /\ (lastGood # None => lastGood \in promoted)
    /\ (phase = "probation" => lastGood # cand)

SurfaceBeforePresent ==
    active = "cand" => (cand # None /\ candHasSurface /\ presentedSurface = cand)

FailedBuildsShunned ==
    /\ failed \subseteq shun
    /\ (cand # None => cand \notin shun)

ActiveVersionCompat ==
    active = "cand" => candCompat

ShunnedNotAlive ==
    liveCands \cap shun = {}

RescueBounds ==
    (phase = "restarting" \/ active = "lg") => lgCrashes < CrashLimit

HeldAndConnPreserved ==
    connUp /\ heldAlive

NoClobberUnreadable ==
    ~clobberedUnreadable

CheckingSettles == (phase = "checking") ~> (phase \in {"running", "probation", "rescue"})
ProbationSettles == (phase = "probation") ~> (phase \in {"running", "rescue"})
RollbackSettles == (phase = "rollbackpending") ~> (phase \in {"running", "restarting", "rescue"})
Settles == []<>(phase \in {"running", "rescue"})
=============================================================================
