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
(* The rest may. A healthy build is never shunned (HealthyNeverShunned).   *)
(* Mode "nohbsend" is the old production peer, which sent the server side  *)
(* no heartbeat: a healthy build's server looks stalled, and it is shunned *)
(* for it. Mode "shuninterrupted" is the old start, which shunned a        *)
(* probation a power loss cut short. A promotion whose save fails stays in *)
(* probation and is tried again (PromoteSaveFails); Mode "exitonsavefail"  *)
(* is the old daemon, which ended on it.                                   *)
(*                                                                         *)
(* The rescue view has a shell behind it: once rescue has shown in this    *)
(* run of the daemon (rescueShown: the view stays until a person closes    *)
(* it), a shell is started, and started again when it ends                 *)
(* (ShellBehindRescue). Mode "noshell" is the old daemon, which dropped    *)
(* what was typed into the view and ran no shell.                          *)
(*                                                                         *)
(* A swap asked for from outside (`core swap`, `core place-app --activate` *)
(* over the daemon's control channel, or queued in swap.next for its next  *)
(* start) is StartSwap: through the check and probation. Mode              *)
(* "activatedirect" is the old `place-app --activate`, which wrote the     *)
(* build into last_good and the ring at once (ActivateDirect), so a build  *)
(* that never passed probation became last_good (LastGoodPromoted fails).  *)
(***************************************************************************)
EXTENDS Integers, FiniteSets, Sequences

CONSTANTS Apps, Mode, CrashLimit, MaxWorldCrashes, Healthy

ASSUME Mode \in {
    "supervisor", "earlygood", "noswitchframe", "noshun",
    "badversion", "noheartbeatrollback", "norescue", "noplacesync", "killnoreap",
    "skipring", "nosigverify", "enospcfail", "clobberunreadable", "deadwarmrollback", "exitonrescue", "nohbsend", "noshell", "activatedirect", "shuninterrupted", "exitonsavefail", "locknoretry", "markdrop", "devnullstop", "noreplacesign", "refusals", "shunrefused", "slowopen"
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
    fromRefused,       \* whether it began while lastGood refused its open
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
    shell,             \* the shell behind the rescue view: "none" or "running"
    rescueShown,       \* the rescue view has shown in this run of the daemon
    markDropped,       \* ghost (H3, Mode "markdrop" only): mark_good failed and was marked done without retry
    keyReplaced,       \* H8: whether `core trust-key --replace` rotated the pinned trust root
    staleManifestKept  \* ghost (H8, Mode "noreplacesign" only): re-placing an already-placed build kept old signature

vars == <<
    placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed,
    phase, active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
    candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
    lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
    diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
    daemon, marked, shell, rescueShown, markDropped, keyReplaced, staleManifestKept, fromRefused
>>
\* Every variable but rescueShown, which each step sets by RescueShownNext: what fairness is stated over.
stepVars == <<
    placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed,
    phase, active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
    candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
    lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
    diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
    daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused
>>

RingRange(r) == {r[i] : i \in 1..Len(r)}

\* Who may fault: a build that is not healthy; and, under the old peer, a healthy one may look stalled.
\* Mode "refusals" is the supervisor with an open that may be refused (CandRefused, RestartLgRefused, RetryRefused): a
\* mode of its own, for the refused states double the model.
Refusals == Mode \in {"refusals", "shunrefused"}
\* A store may take any time to open. Its server says so meanwhile, and core's time for the check runs from when it said so
\* last (waits_from_ms), so a healthy build never runs out of it: CoreOpening.tla shows that, and is where it is modelled. Mode "slowopen" is the old core: a healthy build that
\* opened slowly had no hello to show in time, and had failed.
CandMayFail == cand \notin Healthy \/ Mode = "slowopen"
LgMayFail == lastGood \notin Healthy \/ Mode = "slowopen"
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
    /\ shell = "none"
    /\ rescueShown = FALSE
    /\ markDropped = FALSE
    /\ keyReplaced = FALSE
    /\ staleManifestKept = FALSE
    /\ fromRefused = FALSE

----------------------------------------------------------------------------
\* Step 1: Place (verifies signature and runs automatic apps/ GC).
Place(a) ==
    /\ (a \notin placedMem \/ a \notin placedSigned)
    /\ a \notin shun
    /\ placedMem' = IF a \in placedMem THEN placedMem ELSE (placedMem \intersect KeepApps) \cup {a}
    /\ placedDisk' = IF a \in placedMem
                       THEN (IF Mode = "noplacesync" THEN placedDisk ELSE placedDisk \cup {a})
                       ELSE (IF Mode = "noplacesync" THEN (placedDisk \intersect KeepApps)
                             ELSE (placedDisk \intersect KeepApps) \cup {a})
    /\ IF Mode = "nosigverify"
         THEN /\ placedSigned' = placedSigned
              /\ staleManifestKept' = staleManifestKept
         ELSE IF a \in placedMem /\ Mode = "noreplacesign"
                THEN /\ placedSigned' = placedSigned
                     /\ staleManifestKept' = TRUE
                ELSE /\ placedSigned' = placedSigned \cup {a}
                     /\ staleManifestKept' = staleManifestKept
    /\ UNCHANGED <<
        lastGood, goodRing, promoted, probation, shun, failed, phase, active, presentedSurface,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, lgAlive, lgReadyToPresent,
        lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, fromRefused>>

\* H8 (`core trust-key --replace`): rotates root/trusted_keys, invalidating existing manifest signatures on disk
\* (`placedSigned' = {}`) until re-signed and re-placed via `Place(a)`. Checked exhaustively on `Apps = {1, 2}`
\* (`CoreSupervisorKeyReplace.cfg`, `Healthy = {1}`, `MaxWorldCrashes = 1`, and `WSupervisorNoreplacesign.cfg`) so the
\* 3-app `CoreSupervisor.cfg` ring graph stays ~20s without multiplying by 2^|Apps| signature subsets.
ReplaceTrustKey ==
    /\ Cardinality(Apps) <= 2
    /\ ~keyReplaced
    /\ phase \in {"running", "rescue", "refused"}
    /\ keyReplaced' = TRUE
    /\ placedSigned' = {}
    /\ UNCHANGED <<
        placedMem, placedDisk, lastGood, goodRing, promoted, probation, shun, failed, phase, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning,
        connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild,
        recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell, markDropped, staleManifestKept, fromRefused>>

FlushPlace ==
    /\ placedDisk # placedMem
    /\ placedDisk' = placedMem
    /\ UNCHANGED <<
        placedMem, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase, active,
        presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady,
        candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

----------------------------------------------------------------------------
\* Step 2: Start beside.
StartSwap(a) ==
    /\ ~recordUnreadable
    /\ phase \in {"running", "rescue", "refused"}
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
    /\ fromRefused' = (phase = "refused")
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, shun, failed, active,
        presentedSurface, lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept>>

----------------------------------------------------------------------------
\* Step 3: Check.
\* Where a failed candidate leaves a supervisor whose last_good is not alive: back where the swap was asked from.
Back == IF fromRefused /\ lastGood # None THEN "refused" ELSE "rescue"
FailCheck ==
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = IF Mode = "killnoreap" THEN liveCands ELSE liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE Back
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ EmergencyPersist
    /\ rescueBuild' = IF lgAlive \/ Back = "refused" THEN rescueBuild ELSE cand
    /\ goodRing' = IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, cand, lastGood)
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

CandRenderSurface ==
    /\ phase = "checking"
    /\ candAlive
    /\ ~candHasSurface
    /\ candHasSurface' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

CandCrashAtCheck ==
    /\ CandMayFail
    /\ phase = "checking"
    /\ candAlive
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE Back
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ EmergencyPersist
    /\ rescueBuild' = IF lgAlive \/ Back = "refused" THEN rescueBuild ELSE cand
    /\ goodRing' = IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, cand, lastGood)
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

CandCrashBeforeSwitch ==
    /\ CandMayFail
    /\ phase = "readytoswitch"
    /\ candAlive
    /\ failed' = failed \cup {cand}
    /\ shun' = IF Mode = "noshun" THEN shun ELSE shun \cup {cand}
    /\ liveCands' = liveCands \ {cand}
    /\ probation' = None
    /\ phase' = IF lgAlive THEN "running" ELSE Back
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ EmergencyPersist
    /\ rescueBuild' = IF lgAlive \/ Back = "refused" THEN rescueBuild ELSE cand
    /\ goodRing' = IF Mode = "noshun" THEN goodRing ELSE ShunRing(goodRing, cand, lastGood)
    /\ ResetCand
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, promoted,
        lgAlive, lgReadyToPresent, lgCrashes, connUp, heldAlive, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
                   diskFull, ballast, enospcBricked, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>

\* The promotion's save fails (a full disk with the ballast spent, the record's lock held): the candidate stays in
\* probation and the save is tried again. The old daemon (Mode "exitonsavefail") ended on it.
PromoteSaveFails ==
    /\ phase = "probation"
    /\ candAlive
    /\ candHbOk
    /\ probReady
    /\ daemon' = IF Mode = "exitonsavefail" THEN "exited" ELSE daemon
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive,
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing,
        rescueBuild, recordUnreadable, clobberedUnreadable, crashes, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

StepBackOrRescue(nextShun, nextFailed, nextActive, nextPresented) ==
    LET baseShun == IF Mode = "noshun" THEN nextShun ELSE nextShun \cup {lastGood}
        tail == UsableTail(goodRing, lastGood, baseShun, IF Mode = "nosigverify" THEN placedDisk ELSE (placedDisk \intersect placedSigned)) IN
    IF Mode = "norescue"
      THEN /\ lgCrashes' = lgCrashes + 1
           /\ active' = "none"
           /\ presentedSurface' = nextPresented
           /\ phase' = "restarting"
           /\ lgReadyToPresent' = FALSE
           /\ UNCHANGED <<lastGood, goodRing, skippedRing, rescueBuild, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>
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
              /\ UNCHANGED <<lastGood, lgCrashes, lgReadyToPresent, skippedRing, rescueBuild, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>
         ELSE IF ~swapFromRunning \/ lastGood = None
                THEN /\ shun' = sh1 /\ failed' = fl1 /\ goodRing' = ring1
                     /\ active' = "none"
                     /\ presentedSurface' = None
                     /\ phase' = Back
                     /\ rescueBuild' = IF Back = "refused" THEN rescueBuild ELSE cand
                     /\ UNCHANGED <<lastGood, lgCrashes, lgReadyToPresent, skippedRing, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>
                ELSE IF lgCrashes + 1 < CrashLimit
                       THEN /\ shun' = sh1 /\ failed' = fl1 /\ goodRing' = ring1
                            /\ lgCrashes' = lgCrashes + 1
                            /\ active' = "none"
                            /\ presentedSurface' = presentedSurface
                            /\ phase' = "restarting"
                            /\ lgReadyToPresent' = FALSE
                            /\ UNCHANGED <<lastGood, skippedRing, rescueBuild, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>
                       ELSE StepBackOrRescue(sh1, fl1, active, presentedSurface)
    /\ UNCHANGED <<placedMem, placedDisk, placedSigned, promoted, liveCands, lgAlive, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
              /\ UNCHANGED <<lastGood, goodRing, shun, failed, presentedSurface, skippedRing, rescueBuild, diskFull, ballast, enospcBricked, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>
         ELSE /\ EmergencyPersist
              /\ StepBackOrRescue(shun, failed, "none", presentedSurface)
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, promoted, probation,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

RestartLgReady ==
    /\ phase = "restarting"
    /\ ~lgReadyToPresent
    /\ lgAlive' = TRUE
    /\ lgReadyToPresent' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

RestartLgFail ==
    /\ LgMayFail
    /\ phase = "restarting"
    /\ lgAlive' = FALSE
    /\ lgReadyToPresent' = FALSE
    /\ IF lgCrashes + 1 < CrashLimit
         THEN /\ lgCrashes' = lgCrashes + 1
              /\ active' = "none"
              /\ phase' = "restarting"
              /\ UNCHANGED <<lastGood, goodRing, shun, failed, presentedSurface, skippedRing, rescueBuild, diskFull, ballast, enospcBricked, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>
         ELSE /\ EmergencyPersist
              /\ StepBackOrRescue(shun, failed, "none", presentedSurface)
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, promoted, probation,
        cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface,
        candAlive, liveCands, candHbOk, probReady, swapFromRunning, connUp, heldAlive, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

\* An open refused by what a person mends (the configuration does not read, a lock is held): a third answer beside good
\* and bad, which any build may give, a healthy one too. Mode "shunrefused" is the old core, to which it was a failure.
CandRefused ==
    /\ Refusals
    /\ phase = "checking"
    /\ candAlive
    /\ shun' = IF Mode = "shunrefused" THEN shun \cup {cand} ELSE shun
    /\ failed' = IF Mode = "shunrefused" THEN failed \cup {cand} ELSE failed
    /\ goodRing' = IF Mode = "shunrefused" THEN ShunRing(goodRing, cand, lastGood) ELSE goodRing
    /\ liveCands' = liveCands \ {cand}
    /\ probation' = None
    \* A server that had to end for the swap (terminal_drain_) is started again at once; otherwise last_good waits, refused.
    /\ \/ phase' = IF lgAlive THEN "running" ELSE IF lastGood # None THEN "refused" ELSE "rescue"
       \/ swapFromRunning /\ ~lgAlive /\ lastGood # None /\ phase' = "restarting"
    /\ lgReadyToPresent' = IF phase' = "restarting" THEN FALSE ELSE lgReadyToPresent
    /\ active' = IF lgAlive THEN "lg" ELSE "none"
    /\ presentedSurface' = IF lgAlive THEN lastGood ELSE None
    /\ rescueBuild' = IF lgAlive \/ lastGood # None THEN rescueBuild ELSE cand
    /\ EmergencyPersist
    /\ ResetCand
    /\ UNCHANGED <<placedMem, placedDisk, placedSigned, lastGood, promoted, lgAlive, lgCrashes, connUp, heldAlive, skippedRing, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>

\* last_good's own open refused: nothing counted, nothing shunned, the ring as it was; shown, and tried again.
\* It came as far as its open, so the starts that failed before are no crash loop.
RestartLgRefused ==
    /\ Refusals
    /\ phase = "restarting"
    /\ ~lgReadyToPresent
    /\ phase' = "refused"
    /\ lgAlive' = FALSE
    /\ active' = "none"
    /\ presentedSurface' = None
    /\ lgCrashes' = 0
    /\ UNCHANGED <<placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady, lgReadyToPresent, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>

RetryRefused ==
    /\ Refusals
    /\ phase = "refused"
    /\ phase' = "restarting"
    /\ UNCHANGED <<placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, active, presentedSurface, cand, candCompat, candHello, candSelfCheck, candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady, lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused>>

EnospcHit ==
    /\ ~diskFull
    /\ (ballast \/ Mode = "enospcfail")
    /\ crashes < MaxWorldCrashes
    /\ diskFull' = TRUE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed,
        phase, active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
    \* An interrupted probation is cleared, not shunned: the power loss is not the candidate's fault (the old code,
    \* Mode "shuninterrupted", shunned it, a build that had just passed probation too).
    /\ LET ringAfterProb == IF ~recordUnreadable /\ probation # None /\ Mode = "shuninterrupted"
                              THEN ShunRing(goodRing, probation, lastGood)
                              ELSE goodRing
           shunAfterProb == IF ~recordUnreadable /\ probation # None /\ Mode = "shuninterrupted"
                              THEN shun \cup {probation}
                              ELSE shun
           verifiedDisk == IF Mode = "nosigverify" THEN placedDisk ELSE (placedDisk \intersect placedSigned)
           fbTail == UsableTail(ringAfterProb, lastGood, shunAfterProb, verifiedDisk) IN
       /\ IF ~recordUnreadable /\ probation # None /\ Mode = "shuninterrupted"
            THEN /\ failed' = failed \cup {probation}
                 /\ shun' = shunAfterProb
                 /\ probation' = None
            ELSE /\ UNCHANGED <<failed, shun>>
                 /\ probation' = IF recordUnreadable THEN probation ELSE None
       /\ IF ~recordUnreadable /\ lastGood \in verifiedDisk
            THEN /\ phase' = "restarting"
                 /\ rescueBuild' = rescueBuild
                 /\ lastGood' = lastGood
                 /\ goodRing' = ringAfterProb
            ELSE IF ~recordUnreadable /\ lastGood # None /\ Len(fbTail) >= 1
                   THEN /\ phase' = "restarting"
                        /\ lastGood' = Head(fbTail)
                        /\ goodRing' = fbTail
                        /\ rescueBuild' = rescueBuild
                   ELSE /\ phase' = "rescue"
                        /\ lastGood' = lastGood
                        /\ goodRing' = ringAfterProb
                        /\ rescueBuild' = IF ~recordUnreadable /\ lastGood # None /\ lastGood \notin verifiedDisk
                                            THEN lastGood ELSE None
    /\ ResetCand
    /\ daemon' = "up"
    /\ marked' = FALSE
    /\ shell' = "none"
    /\ UNCHANGED <<placedDisk, placedSigned, promoted, connUp, heldAlive,
                   diskFull, ballast, enospcBricked, skippedRing, recordUnreadable, clobberedUnreadable, markDropped, keyReplaced, staleManifestKept, fromRefused>>

StartUnreadable ==
    /\ ~recordUnreadable
    /\ crashes < MaxWorldCrashes
    /\ phase \in {"running", "rescue", "refused"}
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
              /\ UNCHANGED <<lastGood, goodRing, shun, probation>>
    /\ daemon' = "up"
    /\ marked' = FALSE
    /\ shell' = "none"
    /\ UNCHANGED <<placedDisk, placedSigned, promoted, failed, connUp, heldAlive,
                   diskFull, ballast, enospcBricked, skippedRing, rescueBuild, markDropped, keyReplaced, staleManifestKept, fromRefused>>

RecoverUnreadable ==
    /\ recordUnreadable
    /\ recordUnreadable' = FALSE
    /\ clobberedUnreadable' = FALSE
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes, daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        daemon, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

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
        marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

\* H2: startup/restart encounters a transient supervisor.lock holder (e.g. probe or outgoing teardown).
\* In "supervisor", cli_main retries up to 500 ms until the transient lock clears (while still refusing a real
\* second daemon). In "locknoretry" (pre-H2), a single Code::busy exited the daemon immediately.
DaemonLockTransient ==
    /\ daemon = "up"
    /\ IF Mode = "locknoretry" THEN daemon' = "exited" ELSE UNCHANGED daemon
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused
       >>

\* H3: Daemon::mark_good hits a clearable non-busy error (e.g. ENOSPC / diskFull).
\* In "supervisor", marked stays FALSE and retries after backoff until it succeeds.
\* In "markdrop" (pre-H3), marked was flipped to TRUE without writing the good mark on disk.
DaemonMarkError ==
    /\ daemon = "up"
    /\ ~marked
    /\ IF Mode = "markdrop"
         THEN /\ marked' = TRUE /\ markDropped' = TRUE
         ELSE /\ UNCHANGED <<marked, markDropped>>
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        daemon, shell, keyReplaced, staleManifestKept, fromRefused
       >>

\* H4: non-IPC stdin (/dev/null) returns immediate EOF on frame 0.
\* In "supervisor", is_lifeline_handle() is FALSE for non-IPC handles so the daemon stays up.
\* In "devnullstop" (pre-H4), /dev/null EOF exited the daemon on frame 0.
DaemonDevNullStdin ==
    /\ daemon = "up"
    /\ IF Mode = "devnullstop" THEN daemon' = "exited" ELSE UNCHANGED daemon
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        marked, shell, markDropped, keyReplaced, staleManifestKept, fromRefused
       >>

\* A shell behind the rescue view, once the view has shown in this run (the old daemon ran none).
ShellStart ==
    /\ daemon = "up"
    /\ rescueShown
    /\ shell = "none"
    /\ Mode # "noshell"
    /\ shell' = "running"
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        daemon, marked
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

\* The old `place-app --activate` only: a placed build written straight into last_good and the ring.
ActivateDirect(a) ==
    /\ Mode = "activatedirect"
    /\ phase \in {"running", "rescue", "refused"}
    /\ a \in placedDisk
    /\ a \notin shun
    /\ a # lastGood
    /\ lastGood' = a
    /\ goodRing' = PushRing(goodRing, a)
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        daemon, marked, shell
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

\* The person types `exit`, or the shell dies.
ShellEnd ==
    /\ shell = "running"
    /\ shell' = "none"
    /\ UNCHANGED <<
        placedMem, placedDisk, placedSigned, lastGood, goodRing, promoted, probation, shun, failed, phase,
        active, presentedSurface, cand, candCompat, candHello, candSelfCheck,
        candReady, candHasSurface, candAlive, liveCands, candHbOk, probReady,
        lgAlive, lgReadyToPresent, lgCrashes, swapFromRunning, connUp, heldAlive,
        diskFull, ballast, enospcBricked, skippedRing, rescueBuild, recordUnreadable, clobberedUnreadable, crashes,
        daemon, marked
       , markDropped, keyReplaced, staleManifestKept, fromRefused>>

\* Every step: the view shows from the first step into rescue on, until the daemon restarts (a power loss).
RescueShownNext ==
    rescueShown' = IF crashes' # crashes THEN phase' \in {"rescue", "refused"}
                   ELSE (rescueShown \/ phase' \in {"rescue", "refused"})

SteadyStep ==
    /\ phase \in {"running", "rescue", "refused"}
    /\ UNCHANGED vars

AppNext ==
    \/ \E a \in Apps : Place(a) \/ StartSwap(a) \/ ActivateDirect(a)
    \/ FlushPlace \/ ReplaceTrustKey
    \/ CandHelloPass \/ CandHelloAcceptBad \/ CandHelloReject \/ CandSelfCheckPass \/ CandSelfCheckFail
    \/ CandBecomeReady \/ CandRenderSurface \/ CandCrashAtCheck \/ TimeoutAtCheck \/ FinishCheck
    \/ FrameSwitch \/ CandCrashBeforeSwitch
    \/ ProbationAdvance \/ Promote \/ PromoteSaveFails \/ CandCrashProbation \/ CandHbStall
    \/ ProbationHbTimeout \/ FrameRollback \/ LastGoodIdleCrash
    \/ RunningLgCrash \/ RestartLgReady \/ FrameRestartPresent \/ RestartLgFail
    \/ CandRefused \/ RestartLgRefused \/ RetryRefused
    \/ EnospcHit \/ PowerLoss \/ StartUnreadable \/ RecoverUnreadable \/ SteadyStep

\* Everything else happens only while the daemon is up.
Next ==
    /\ \/ DaemonMark \/ DaemonExit \/ DaemonLockTransient \/ DaemonMarkError \/ DaemonDevNullStdin \/ ShellStart \/ ShellEnd
       \/ daemon = "up" /\ AppNext
    /\ RescueShownNext

Fairness ==
    /\ WF_stepVars(FlushPlace)
    /\ WF_stepVars(CandHelloReject)
    /\ WF_stepVars(TimeoutAtCheck)
    /\ WF_stepVars(FinishCheck)
    /\ WF_stepVars(FrameSwitch)
    /\ WF_stepVars(ProbationAdvance)
    /\ WF_stepVars(Promote)
    /\ WF_stepVars(ProbationHbTimeout)
    /\ WF_stepVars(FrameRollback)
    /\ WF_stepVars(RestartLgReady)
    /\ WF_stepVars(FrameRestartPresent)
    /\ WF_stepVars(RestartLgFail)
    /\ WF_stepVars(RetryRefused)
    /\ WF_stepVars(DaemonMark)
    /\ WF_stepVars(ShellStart)
    \* A healthy candidate goes through its check: it says hello, passes its self-check, is ready and draws.
    /\ WF_stepVars(CandHelloPass /\ cand \in Healthy)
    /\ WF_stepVars(CandSelfCheckPass /\ cand \in Healthy)
    /\ WF_stepVars(CandBecomeReady /\ cand \in Healthy)
    /\ WF_stepVars(CandRenderSurface /\ cand \in Healthy)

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
    /\ phase \in {"running", "checking", "readytoswitch", "probation", "rollbackpending", "restarting", "rescue", "refused"}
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
    /\ daemon \in {"up", "exited"} /\ marked \in BOOLEAN
    /\ shell \in {"none", "running"} /\ rescueShown \in BOOLEAN
    /\ keyReplaced \in BOOLEAN /\ staleManifestKept \in BOOLEAN /\ fromRefused \in BOOLEAN

PlacedValid ==
    /\ (lastGood # None => lastGood \in placedDisk)
    /\ (probation # None => probation \in placedDisk)
    /\ (\A g \in RingRange(goodRing) : g \in placedDisk)

PlacedAlwaysSigned == (~keyReplaced => placedMem \subseteq placedSigned) /\ ~staleManifestKept
RePlaceUpdatesSignature == ~staleManifestKept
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

\* A healthy build is never shunned: not for silence (the old peer), not for a power loss in its probation.
HealthyNeverShunned == (shun \cap Healthy) = {}

\* The core never exits for an application or a record: it runs one, or shows rescue.
CoreUp == daemon = "up"

\* H3: marked is never set without the good mark actually written on disk.
MarkedMeansWritten == ~markDropped
\* Behind the rescue view there is a shell: once the view shows, one runs soon (unless the daemon restarts first).
ShellBehindRescue == rescueShown ~> (shell = "running" \/ ~rescueShown)
\* And it marks its own build good, whatever the application does (after the last restart of the world).
MarksGood == <>[]marked

\* A refused last_good is tried again, always.
RefusedIsRetried == (phase = "refused") ~> (phase # "refused")
CheckingSettles == (phase = "checking") ~> (phase \in {"running", "probation", "rescue", "refused"})
ProbationSettles == (phase = "probation") ~> (phase \in {"running", "rescue", "refused"})
RollbackSettles == (phase = "rollbackpending") ~> (phase \in {"running", "restarting", "rescue", "refused"})
Settles == []<>(phase \in {"running", "rescue", "refused"})
=============================================================================
