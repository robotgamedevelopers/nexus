---------------------------- MODULE CoreSupervisor ----------------------------
(***************************************************************************)
(* nexus core, layer 7: application supervisor (core/supervisor/).         *)
(* Paired (server, window) swap state machine with Core.schema versioning, *)
(* pinned ML-DSA-65 + Ed25519 signature verification, 3-deep good_ring     *)
(* with automatic apps/ GC and automatic ring step-back, ping-pong slot +  *)
(* ballast ENOSPC survival, frame-boundary presentation switches, 2-minute *)
(* warm probation, and crash-loop transition to Rescue mode.               *)
(*                                                                         *)
(* The daemon that runs it (core/supervisor/daemon.h, `core run`) is here  *)
(* too: daemon is "up" or "exited", and marked is its core build's good    *)
(* mark, written in this run. The daemon never exits for anything an       *)
(* application or the record does (CoreUp), and it marks its build good on *)
(* its own health, whatever the application's phase (MarksGood). Mode      *)
(* "exitonrescue" is the old `core run`: it ended when it found itself in  *)
(* rescue with a last_good recorded, or the record unreadable, before its  *)
(* mark, and marked only with an application running.                     *)
(*                                                                         *)
(* Healthy is the builds with no fault of their own: they pass their check *)
(* and answer every heartbeat, so they never crash, hang, fail or stall.   *)
(* The rest may. A healthy build is never shunned for a fault              *)
(* (HealthyNeverShunned; interrupted is the ghost of a probation a power   *)
(* loss cut short). Mode "nohbsend" is the old production peer, which sent *)
(* the server side no heartbeat: a healthy build's server looks stalled,   *)
(* and it is shunned for it.                                               *)
(***************************************************************************)
EXTENDS Integers, FiniteSets, Sequences

CONSTANTS Apps, Mode, CrashLimit, MaxWorldCrashes, Healthy

ASSUME Mode \in {
    "supervisor", "earlygood", "noswitchframe", "noshun",
    "badversion", "noheartbeatrollback", "norescue", "noplacesync", "killnoreap",
    "skipring", "nosigverify", "enospcfail", "clobberunreadable", "deadwarmrollback", "exitonrescue", "nohbsend"
}
ASSUME Healthy \subseteq Apps

None == 0
First == CHOOSE a \in Apps : \A b \in Apps : a <= b

VARIABLES
    placedMem,         \* apps visible under apps/<hash>/
    placedDisk,        \* apps durably flushed under apps/<hash>/
    placedSigned,      \* apps validly signed (Ed25519 + ML-DSA-65)
    lastGood,          \* persisted L3 last_good build
    goodRing,          \* sequence of up to 3 promoted builds (Head = lastGood)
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
    diskFull,          \* whether non-slot disk writes currently hit ENOSPC
    ballast,           \* whether emergency ballast file is available
    enospcBricked,     \* ghost: emergency rollback bricked on ENOSPC
    skippedRing,       \* ghost: dropped to rescue while fallback existed in goodRing
    rescueBuild,       \* last build id saved into rescue_build (or None)
    recordUnreadable,  \* persisted L3 record is unreadable/corrupt on disk
    clobberedUnreadable, \* ghost: unreadable L3 record was overwritten on disk
    crashes,           \* world power losses so far
    daemon,            \* the core's own process: "up" or "exited"
    marked,            \* the daemon has written its core build's good mark in this run
    interrupted        \* ghost: builds shunned because a power loss cut their probation short

vars == <<
    placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed,
    phase, active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
    candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
    lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
    diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
    daemon, marked, interrupted
>>

RingRange(r) == {r[i] : i \in 1..Len(r)}

\* Who may fault: a build that is not healthy; and, under the old peer, a healthy one may look stalled.
CandMayFail == cand \notin Healthy
LgMayFail == lastGood \notin Healthy
CandMayStall == cand \notin Healthy \/ Mode = "nohbsend"
LgMayStall == lastGood \notin Healthy \/ Mode = "nohbsend"

PushRing(r, a) ==
    LET rest == SelectSeq(r, LAMBDA x : x # a)
        comb == <<a >> \o rest
        cap == IF Len(comb) > 3 THEN 3 ELSE Len(comb)
    IN SubSeq(comb, 1, cap)

ShunRing(r, bad, lg) ==
    SelectSeq(r, LAMBDA g : g # bad \/ g = lg)

KeepApps == {lastGood, probation, rescueBuild} \cup RingRange(goodRing)

UsableTail(r, bad, sh, pl) ==
    SelectSeq(r, LAMBDA g : g # bad /\ g \notin sh /\ g \in pl)

EmergencyPersist ==
    IF diskFull /\ Mode = "enospcfail"
      THEN /\ enospcBricked' = TRUE
           /\ UNCHANGED <<diskFull, ballast>>
      ELSE /\ ballast' = IF diskFull THEN FALSE ELSE ballast
           /\ diskFull' = FALSE
           /\ enospcBricked' = enospcBricked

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
    /\ placedSigned = {First}
    /\ lastGood = First
    /\ goodRing = <<First>>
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
    /\ diskFull = FALSE
    /\ ballast = IF Mode = "enospcfail" THEN FALSE ELSE TRUE
    /\ enospcBricked = FALSE
    /\ skippedRing = FALSE
    /\ rescueBuild = None
    /\ recordUnreadable = FALSE
    /\ clobberedUnreadable = FALSE
    /\ crashes = 0
    /\ daemon = "up"
    /\ marked = FALSE
    /\ interrupted = {}

----------------------------------------------------------------------------
\* Step 1: Place (verifies signature and runs automatic apps/ GC).
Place(a) ==
    /\ a \notin placedMem
    /\ a \notin shun
    /\ placedMem' = (placedMem \intersect KeepApps) \cup {a}
    /\ placedDisk' = IF Mode = "noplacesync" THEN (placedDisk \intersect KeepApps)
                     ELSE (placedDisk \intersect KeepApps) \cup {a}
    /\ placedSigned' = IF Mode = "nosigverify" THEN placedSigned ELSE placedSigned \cup {a}
    /\ UNCHANGED <<
        lastGood, goodRing, promoted, probation, shun, failed, phase, active, presentedSurface,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, lgAlive, lgReadyToPresent,
        lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

FlushPlace ==
    /\ placedDisk # placedMem
    /\ placedDisk' = placedMem
    /\ UNCHANGED <<
        placedMem, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

----------------------------------------------------------------------------
\* Step 2: Start beside.
StartSwap(a) ==
    /\ ~recordUnreadable
    /\ phase \in {"running", "rescue"}
    /\ a \in placedMem
    /\ a \in placedSigned \/ Mode = "nosigverify"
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
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, shun, failed, active,
        presentedSurface, lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

----------------------------------------------------------------------------
\* Step 3: Check.
FailCheck ==
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = IF Mode = "killnoreap" THEN liveCands ELSE liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE "rescue"
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ EmergencyPersist
    /\ rescueBuild' = IF lgAlive THEN rescueBuild ELSE cand
    /\ goodRing' = IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, cand, lastGood)
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandHelloPass ==
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHello
    /\ candCompat' = TRUE
    /\ candHello' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandHelloAcceptBad ==
    /\ Mode = "badversion"
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHello
    /\ candCompat' = FALSE
    /\ candHello' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandHelloReject ==
    /\ CandMayFail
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
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandSelfCheckFail ==
    /\ CandMayFail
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
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandRenderSurface ==
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHasSurface
    /\ candHasSurface' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandCrashAtCheck ==
    /\ CandMayFail
    /\ phase = "checking"
    /\ candAlive
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE "rescue"
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ EmergencyPersist
    /\ rescueBuild' = IF lgAlive THEN rescueBuild ELSE cand
    /\ goodRing' = IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, cand, lastGood)
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

TimeoutAtCheck ==
    /\ CandMayFail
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
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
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
    /\ goodRing' = IF Mode = "earlygood" THEN PushRing(goodRing, cand) ELSE goodRing
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, promoted, probation, shun, failed, cand, candCompat,
        candHello, candSelfCheck, candReady, candHasSurface, candAlive, liveCands,
        candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandCrashBeforeSwitch ==
    /\ CandMayFail
    /\ phase = "readytoswitch"
    /\ candAlive
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE "rescue"
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ EmergencyPersist
    /\ rescueBuild' = IF lgAlive THEN rescueBuild ELSE cand
    /\ goodRing' = IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, cand, lastGood)
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

----------------------------------------------------------------------------
\* Step 5 & 6: Probation & Promotion / Rollback / 3-deep Ring Step-Back.
ProbationAdvance ==
    /\ phase = "probation"
    /\ candAlive
    /\ candHbOk
    /\ ~probReady
    /\ probReady' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

Promote ==
    /\ phase = "probation"
    /\ candAlive
    /\ candHbOk
    /\ probReady
    /\ lastGood' = cand
    /\ goodRing' = PushRing(goodRing, cand)
    /\ promoted' = promoted \cup {cand}
    /\ probation' = None
    /\ active' = "lg"
    /\ presentedSurface' = cand
    /\ liveCands' = liveCands \ {cand}
    /\ lgAlive' = TRUE
    /\ lgCrashes' = 0
    /\ phase' = "running"
    /\ rescueBuild' = None
    /\ ResetCand
    /\ UNCHANGED <<placedMem, placedDisk, placedSigned, shun, failed, lgReadyToPresent, connUp, heldAlive,
                   diskFull, ballast, enospcBricked, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted>>

CandCrashProbation ==
    /\ CandMayFail
    /\ phase = "probation"
    /\ candAlive
    /\ candAlive' = FALSE
    /\ liveCands' = liveCands \ {cand}
    /\ phase' = "rollbackpending"
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes,
        swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

CandHbStall ==
    /\ CandMayStall
    /\ phase = "probation"
    /\ candAlive
    /\ candHbOk
    /\ candHbOk' = FALSE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

ProbationHbTimeout ==
    /\ phase = "probation"
    /\ ~candHbOk
    /\ Mode # "noheartbeatrollback"
    /\ candAlive' = FALSE
    /\ liveCands' = IF Mode = "killnoreap" THEN liveCands ELSE liveCands \ {cand}
    /\ phase' = "rollbackpending"
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes,
        swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

StepBackOrRescue(nextShun, nextFailed, nextActive, nextPresented) ==
    LET baseShun == IF Mode = "noshun" THEN nextShun ELSE nextShun \cup {lastGood}
        tail == UsableTail(goodRing, lastGood, baseShun, placedDisk) IN
    IF Mode = "norescue"
      THEN /\ lgCrashes' = lgCrashes + 1
           /\ active' = "none"
           /\ presentedSurface' = nextPresented
           /\ phase' = "restarting"
           /\ lgReadyToPresent' = FALSE
           /\ UNCHANGED <<lastGood, goodRing, skippedRing, rescueBuild, daemon, marked, interrupted>>
           /\ shun' = nextShun /\ failed' = nextFailed
      ELSE IF Len(tail) >= 1 /\ Mode # "skipring"
             THEN /\ shun' = baseShun
                  /\ failed' = nextFailed \cup {lastGood}
                  /\ goodRing' = tail
                  /\ lastGood' = Head(tail)
                  /\ lgCrashes' = 0
                  /\ active' = "none"
                  /\ presentedSurface' = nextPresented
                  /\ phase' = "restarting"
                  /\ lgReadyToPresent' = FALSE
                  /\ skippedRing' = skippedRing
                  /\ rescueBuild' = rescueBuild
             ELSE /\ skippedRing' = IF Len(tail) >= 1 /\ Mode = "skipring" THEN TRUE ELSE skippedRing
                  /\ shun' = baseShun
                  /\ failed' = nextFailed \cup {lastGood}
                  /\ goodRing' = IF Mode = "skipring" THEN tail ELSE <<>>
                  /\ lastGood' = IF Mode = "skipring" THEN lastGood ELSE None
                  /\ rescueBuild' = lastGood
                  /\ lgCrashes' = CrashLimit
                  /\ active' = "none"
                  /\ presentedSurface' = None
                  /\ phase' = "rescue"
                  /\ lgReadyToPresent' = FALSE

FrameRollback ==
    /\ phase = "rollbackpending"
    /\ probation' = None
    /\ EmergencyPersist
    /\ ResetCand
    /\ LET sh1 == IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
           fl1 == failed \cup {cand} IN
       LET ring1 == IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, cand, lastGood) IN
       IF (lgAlive \/ (Mode = "deadwarmrollback" /\ swapFromRunning /\ lastGood # None))
         THEN /\ shun' = sh1 /\ failed' = fl1 /\ goodRing' = ring1
              /\ active' = "lg"
              /\ presentedSurface' = lastGood
              /\ phase' = "running"
              /\ UNCHANGED <<lastGood, lgCrashes, lgReadyToPresent, skippedRing, rescueBuild, daemon, marked, interrupted>>
         ELSE IF ~swapFromRunning \/ lastGood = None
                THEN /\ shun' = sh1 /\ failed' = fl1 /\ goodRing' = ring1
                     /\ active' = "none"
                     /\ presentedSurface' = None
                     /\ phase' = "rescue"
                     /\ rescueBuild' = cand
                     /\ UNCHANGED <<lastGood, lgCrashes, lgReadyToPresent, skippedRing, daemon, marked, interrupted>>
                ELSE IF lgCrashes + 1 < CrashLimit
                       THEN /\ shun' = sh1 /\ failed' = fl1 /\ goodRing' = ring1
                            /\ lgCrashes' = lgCrashes + 1
                            /\ active' = "none"
                            /\ presentedSurface' = presentedSurface
                            /\ phase' = "restarting"
                            /\ lgReadyToPresent' = FALSE
                            /\ UNCHANGED <<lastGood, skippedRing, rescueBuild, daemon, marked, interrupted>>
                       ELSE StepBackOrRescue(sh1, fl1, active, presentedSurface)
    /\ UNCHANGED <<placedMem, placedDisk, placedSigned, promoted, liveCands, lgAlive, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted>>

LastGoodIdleCrash ==
    /\ LgMayFail
    /\ phase \in {"checking", "readytoswitch", "probation"}
    /\ lgAlive
    /\ lgAlive' = FALSE
    /\ active' = IF active = "lg" THEN "none" ELSE active
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

RunningLgCrash ==
    /\ LgMayStall
    /\ phase = "running"
    /\ lgAlive
    /\ lgAlive' = FALSE
    /\ IF lgCrashes + 1 < CrashLimit
         THEN /\ lgCrashes' = lgCrashes + 1
              /\ active' = "none"
              /\ phase' = "restarting"
              /\ lgReadyToPresent' = FALSE
              /\ UNCHANGED <<lastGood, goodRing, shun, failed, presentedSurface, skippedRing, rescueBuild, diskFull, ballast, enospcBricked, daemon, marked, interrupted>>
         ELSE /\ EmergencyPersist
              /\ StepBackOrRescue(shun, failed, "none", presentedSurface)
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, promoted, probation,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

RestartLgReady ==
    /\ phase = "restarting"
    /\ ~lgReadyToPresent
    /\ lgAlive' = TRUE
    /\ lgReadyToPresent' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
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
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, lgAlive, lgCrashes,
        swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

RestartLgFail ==
    /\ LgMayFail
    /\ phase = "restarting"
    /\ lgAlive' = FALSE
    /\ lgReadyToPresent' = FALSE
    /\ IF lgCrashes + 1 < CrashLimit
         THEN /\ lgCrashes' = lgCrashes + 1
              /\ active' = "none"
              /\ phase' = "restarting"
              /\ UNCHANGED <<lastGood, goodRing, shun, failed, presentedSurface, skippedRing, rescueBuild, diskFull, ballast, enospcBricked, daemon, marked, interrupted>>
         ELSE /\ EmergencyPersist
              /\ StepBackOrRescue(shun, failed, "none", presentedSurface)
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, promoted, probation,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

EnospcHit ==
    /\ ~diskFull
    /\ (ballast \/ Mode = "enospcfail")
    /\ crashes < MaxWorldCrashes
    /\ diskFull' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed,
        phase, active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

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
    /\ interrupted' = IF ~recordUnreadable /\ probation # None /\ Mode # "noshun"
                         THEN interrupted \cup {probation} ELSE interrupted
    /\ IF ~recordUnreadable /\ probation # None
         THEN /\ failed' = failed \cup {probation}
              /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {probation}
              /\ goodRing' = IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, probation, lastGood)
              /\ probation' = None
         ELSE /\ UNCHANGED <<failed, shun, goodRing, probation>>
    /\ ResetCand
    /\ IF ~recordUnreadable /\ lastGood \in placedDisk
         THEN /\ phase' = "restarting"
              /\ rescueBuild' = rescueBuild
         ELSE /\ phase' = "rescue"
              /\ rescueBuild' = None
    /\ daemon' = "up"
    /\ marked' = FALSE
    /\ UNCHANGED <<placedDisk, placedSigned, lastGood, promoted, connUp, heldAlive,
                   diskFull, ballast, enospcBricked, skippedRing, recordUnreadable, clobberedUnreadable>>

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
              /\ goodRing' = <<>>
              /\ shun' = {}
              /\ probation' = None
         ELSE /\ clobberedUnreadable' = FALSE
              /\ recordUnreadable' = TRUE
              /\ UNCHANGED <<lastGood, goodRing, shun, probation, interrupted>>
    /\ daemon' = "up"
    /\ marked' = FALSE
    /\ UNCHANGED <<placedDisk, placedSigned, promoted, failed, connUp, heldAlive,
                   diskFull, ballast, enospcBricked, skippedRing, rescueBuild, interrupted>>

RecoverUnreadable ==
    /\ recordUnreadable
    /\ recordUnreadable' = FALSE
    /\ clobberedUnreadable' = FALSE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, interrupted
       >>

\* The daemon marks its core build good on its own health: whatever the application's phase. The old `core run`
\* (Mode "exitonrescue") marked only with an application running or probation (or none recorded at all).
DaemonMark ==
    /\ daemon = "up"
    /\ ~marked
    /\ Mode # "exitonrescue" \/ phase \in {"running", "probation"} \/ lastGood = None
    /\ marked' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        daemon, interrupted
       >>

\* The old `core run` only: before its mark, with a last_good recorded and no application running, it ended.
DaemonExit ==
    /\ Mode = "exitonrescue"
    /\ daemon = "up"
    /\ ~marked
    /\ lastGood # None
    /\ phase \notin {"running", "probation"}
    /\ daemon' = "exited"
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        marked, interrupted
       >>

SteadyStep ==
    /\ phase \in {"running", "rescue"}
    /\ UNCHANGED vars

AppNext ==
    \/ \E a \in Apps : Place(a) \/ StartSwap(a)
    \/ FlushPlace
    \/ CandHelloPass \/ CandHelloAcceptBad \/ CandHelloReject \/ CandSelfCheckPass \/ CandSelfCheckFail
    \/ CandBecomeReady \/ CandRenderSurface \/ CandCrashAtCheck \/ TimeoutAtCheck \/ FinishCheck
    \/ FrameSwitch \/ CandCrashBeforeSwitch
    \/ ProbationAdvance \/ Promote \/ CandCrashProbation \/ CandHbStall
    \/ ProbationHbTimeout \/ FrameRollback \/ LastGoodIdleCrash
    \/ RunningLgCrash \/ RestartLgReady \/ FrameRestartPresent \/ RestartLgFail
    \/ EnospcHit \/ PowerLoss \/ StartUnreadable \/ RecoverUnreadable \/ SteadyStep

\* Everything else happens only while the daemon is up.
Next ==
    \/ DaemonMark \/ DaemonExit
    \/ daemon = "up" /\ AppNext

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
    /\ WF_vars(DaemonMark)
    \* A healthy candidate goes through its check: it says hello, passes its self-check, is ready and draws.
    /\ WF_vars(CandHelloPass /\ cand \in Healthy)
    /\ WF_vars(CandSelfCheckPass /\ cand \in Healthy)
    /\ WF_vars(CandBecomeReady /\ cand \in Healthy)
    /\ WF_vars(CandRenderSurface /\ cand \in Healthy)

Spec == Init /\ [][Next]_vars /\ Fairness

----------------------------------------------------------------------------

TypeOK ==
    /\ placedDisk \subseteq placedMem /\ placedMem \subseteq Apps
    /\ placedSigned \subseteq Apps
    /\ lastGood \in Apps \cup {None}
    /\ Len(goodRing) <= 3 /\ RingRange(goodRing) \subseteq Apps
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
    /\ diskFull \in BOOLEAN /\ ballast \in BOOLEAN /\ enospcBricked \in BOOLEAN /\ skippedRing \in BOOLEAN /\ rescueBuild \in Apps \cup {None}
    /\ recordUnreadable \in BOOLEAN /\ clobberedUnreadable \in BOOLEAN
    /\ crashes \in 0..MaxWorldCrashes
    /\ daemon \in {"up", "exited"} /\ marked \in BOOLEAN /\ interrupted \subseteq Apps

PlacedValid ==
    /\ (lastGood # None => lastGood \in placedDisk)
    /\ (probation # None => probation \in placedDisk)
    /\ (\A g \in RingRange(goodRing) : g \in placedDisk)

PlacedAlwaysSigned == placedMem \subseteq placedSigned
LastGoodPromoted ==
    /\ (lastGood # None => lastGood \in promoted)
    /\ (phase = "probation" => lastGood # cand)

SurfaceBeforePresent ==
    active = "cand" => (cand # None /\ candHasSurface /\ presentedSurface = cand)

ActiveLgAlive ==
    active = "lg" => (lgAlive /\ lastGood # None)

FailedBuildsShunned ==
    /\ failed \subseteq shun
    /\ (cand # None => cand \notin shun)

ActiveVersionCompat ==
    active = "cand" => candCompat

ShunnedNotAlive ==
    liveCands \cap shun = {}

RescueBounds ==
    (phase = "restarting" \/ active = "lg") => lgCrashes < CrashLimit

RingStepBackBeforeRescue == ~skippedRing
EmergencyRollbackSucceeds == ~enospcBricked
HeldAndConnPreserved == connUp /\ heldAlive
NoClobberUnreadable == ~clobberedUnreadable

\* A healthy build is never shunned for a fault (only, before the record fix, for an interrupted probation).
HealthyNeverShunned == ((shun \ interrupted) \cap Healthy) = {}

\* The core never exits for an application or a record: it runs one, or shows rescue.
CoreUp == daemon = "up"
\* And it marks its own build good, whatever the application does (after the last restart of the world).
MarksGood == <>[]marked

CheckingSettles == (phase = "checking") ~> (phase \in {"running", "probation", "rescue"})
ProbationSettles == (phase = "probation") ~> (phase \in {"running", "rescue"})
RollbackSettles == (phase = "rollbackpending") ~> (phase \in {"running", "restarting", "rescue"})
Settles == []<>(phase \in {"running", "rescue"})
=============================================================================
