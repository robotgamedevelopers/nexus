------------------------------ MODULE CoreSystem ------------------------------
(***************************************************************************)
(* nexus core, Pillar 2: Simultaneous Cross-Layer System Composition       *)
(* (Boot L2 + Record L3 + Link L4 + Held L5 + Interface L6 + Supervisor L7)*)
(*                                                                         *)
(* Models cross-layer failure modes invisible to isolated layer models:    *)
(*   - Core restarts mid-probation while Held processes exist & Link roams *)
(*   - Candidate crashes at frame-switch boundary while a Held child exits *)
(*     and CoreRecord write hits mid-write power loss                      *)
(*   - Multi-generation rollbacks, shun persistence, Rescue entry/recovery *)
(*     preserving Link session (zero SSH redial) & live Held children      *)
(*   - LastGood crash while rollbackpending before FrameRollback ticks     *)
(*   - Corrupt CoreRecord recovery without clobbering unreadable disk      *)
(*   - Rescue chord isolation across L6 Interface under all phases         *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS
    Cores,          \* Core builds for Boot L2 (e.g. {1, 2})
    Apps,           \* App builds for Supervisor L7 (e.g. {1, 2, 3})
    HeldSlots,      \* Held process slots for Held L5 (e.g. {1})
    Endpoints,      \* Network endpoints for Link L4 (e.g. {"e1", "e2"})
    MaxFaults,      \* Max world faults (power losses, restarts, disk corrupt)
    CrashLimit,     \* Supervisor lastGood crash-loop limit before Rescue
    MaxEpoch,       \* Max Core boot epochs
    Mode            \* "system" or reversed cross-layer witness mode

ASSUME Mode \in {
    "system",
    "shun_last_good",
    "stale_rollback_lg",
    "redial_link_on_swap",
    "kill_held_on_swap",
    "stale_pid_on_restart",
    "clobber_corrupt",
    "rescue_leak",
    "early_promote",
    "nodurable_record",
    "noplacesync"
}

None == 0
FirstCore == CHOOSE c \in Cores : \A d \in Cores : c <= d
FirstApp == CHOOSE a \in Apps : \A b \in Apps : a <= b

VARIABLES
    \* L2 Boot
    bootMem, bootDisk, bootCurrent, bootFallback, bootGood, bootTried, bootRefused,
    coreEpoch, coreBuild,
    \* L3 CoreRecord (two-step atomic durable_replace + lock + bit-rot)
    recDisk, recWrite, recCorruptEver,
    \* L4 Link (encrypted UDP session with roaming & outage, preserved across swaps)
    linkClientEp, linkServerPeer, linkOutage, linkAcked, linkRedials, linkAuthOk,
    \* L5 Held processes
    heldState, heldHandles, heldLentTo, heldRecEpoch, heldReaps, heldKilledBySwap,
    heldStaleAdopted, heldLeakedHandle,
    \* L6 Interface
    ifacePhase, ifaceCompat, ifaceRescueLeak, ifacePreHelloLeak,
    \* L7 Supervisor
    appMem, appDisk, supPhase, supActive, supPresented, supCand, supCandChecked,
    supCandHbOk, supProbReady, supLgAlive, supLgCrashes, supSwapFromRunning,
    \* Fault counter
    faults

bootVars == <<bootMem, bootDisk, bootCurrent, bootFallback, bootGood, bootTried, bootRefused, coreEpoch, coreBuild>>
recVars  == <<recDisk, recWrite, recCorruptEver>>
linkVars == <<linkClientEp, linkServerPeer, linkOutage, linkAcked, linkRedials, linkAuthOk>>
heldVars == <<heldState, heldHandles, heldLentTo, heldRecEpoch, heldReaps, heldKilledBySwap, heldStaleAdopted, heldLeakedHandle>>
ifaceVars == <<ifacePhase, ifaceCompat, ifaceRescueLeak, ifacePreHelloLeak>>
supVars  == <<appMem, appDisk, supPhase, supActive, supPresented, supCand, supCandChecked,
              supCandHbOk, supProbReady, supLgAlive, supLgCrashes, supSwapFromRunning>>

vars == <<bootVars, recVars, linkVars, heldVars, ifaceVars, supVars, faults>>

InitRec == [
    state |-> "ok",
    lastGood |-> FirstApp,
    probActive |-> FALSE,
    probCand |-> None,
    shun |-> {},
    held |-> {}
]

Init ==
    /\ bootMem = {FirstCore} /\ bootDisk = {FirstCore}
    /\ bootCurrent = FirstCore /\ bootFallback = FirstCore
    /\ bootGood = {FirstCore} /\ bootTried = {FirstCore} /\ bootRefused = {}
    /\ coreEpoch = 1 /\ coreBuild = FirstCore
    /\ recDisk = InitRec /\ recWrite = [active |-> FALSE, op |-> "none", next |-> InitRec] /\ recCorruptEver = FALSE
    /\ linkClientEp = "e1" /\ linkServerPeer = "e1" /\ linkOutage = FALSE
    /\ linkAcked = TRUE /\ linkRedials = 0 /\ linkAuthOk = TRUE
    /\ heldState = [h \in HeldSlots |-> "none"]
    /\ heldHandles = [h \in HeldSlots |-> 0]
    /\ heldLentTo = [h \in HeldSlots |-> "none"]
    /\ heldRecEpoch = [h \in HeldSlots |-> 0]
    /\ heldReaps = [h \in HeldSlots |-> 0]
    /\ heldKilledBySwap = FALSE /\ heldStaleAdopted = FALSE /\ heldLeakedHandle = FALSE
    /\ ifacePhase = "ready" /\ ifaceCompat = TRUE /\ ifaceRescueLeak = FALSE /\ ifacePreHelloLeak = FALSE
    /\ appMem = {FirstApp} /\ appDisk = {FirstApp}
    /\ supPhase = "running" /\ supActive = "lg" /\ supPresented = FirstApp
    /\ supCand = None /\ supCandChecked = FALSE /\ supCandHbOk = TRUE /\ supProbReady = FALSE
    /\ supLgAlive = TRUE /\ supLgCrashes = 0 /\ supSwapFromRunning = FALSE
    /\ faults = 0

----------------------------------------------------------------------------
\* L2 Boot: core build installation, flushing, and boot-time good marking.

BootInstall(c) ==
    /\ c \notin bootRefused /\ c # bootCurrent
    /\ bootMem' = bootMem \cup {c}
    /\ bootDisk' = IF Mode = "noplacesync" THEN bootDisk ELSE bootDisk \cup {c}
    /\ bootCurrent' = c
    /\ UNCHANGED <<bootFallback, bootGood, bootTried, bootRefused, coreEpoch, coreBuild,
                 recVars, linkVars, heldVars, ifaceVars, supVars, faults>>

BootFlush ==
    /\ bootDisk # bootMem
    /\ bootDisk' = bootMem
    /\ UNCHANGED <<bootMem, bootCurrent, bootFallback, bootGood, bootTried, bootRefused, coreEpoch, coreBuild,
                 recVars, linkVars, heldVars, ifaceVars, supVars, faults>>

BootMarkGood ==
    /\ coreBuild \notin bootGood /\ coreBuild \notin bootRefused
    /\ bootGood' = bootGood \cup {coreBuild}
    /\ bootFallback' = coreBuild
    /\ UNCHANGED <<bootMem, bootDisk, bootCurrent, bootTried, bootRefused, coreEpoch, coreBuild,
                 recVars, linkVars, heldVars, ifaceVars, supVars, faults>>

----------------------------------------------------------------------------
\* L3 CoreRecord: atomic write completion + external bit-rot.

CommitRecordWrite ==
    /\ recWrite.active
    /\ recDisk' = recWrite.next
    /\ IF recWrite.op = "promote"
       THEN /\ supPhase' = "running"
            /\ supActive' = "lg"
            /\ supPresented' = supCand
            /\ supCand' = None
            /\ supCandChecked' = FALSE
            /\ supProbReady' = FALSE
            /\ supLgAlive' = TRUE
            /\ supLgCrashes' = 0
            /\ supSwapFromRunning' = FALSE
            /\ heldLentTo' = [h \in HeldSlots |-> IF heldLentTo[h] = "cand" THEN "lg" ELSE "none"]
            /\ recWrite' = [active |-> FALSE, op |-> "none", next |-> InitRec]
            /\ UNCHANGED <<bootVars, recCorruptEver, linkVars, heldState, heldHandles, heldRecEpoch,
                         heldReaps, heldKilledBySwap, heldStaleAdopted, heldLeakedHandle,
                         ifaceVars, appMem, appDisk, supCandHbOk, faults>>
       ELSE /\ recWrite' = [active |-> FALSE, op |-> "none", next |-> InitRec]
            /\ UNCHANGED <<bootVars, recCorruptEver, linkVars, heldVars, ifaceVars, supVars, faults>>

CorruptRecord ==
    /\ faults < MaxFaults
    /\ ~recWrite.active
    /\ recDisk.state = "ok"
    /\ recDisk' = [recDisk EXCEPT !.state = "corrupt"]
    /\ recCorruptEver' = TRUE
    /\ faults' = faults + 1
    /\ UNCHANGED <<bootVars, recWrite, linkVars, heldVars, ifaceVars, supVars>>

----------------------------------------------------------------------------
\* L4 Link: concurrent packet progression, port roaming, outages, and forge drops.

LinkRoam ==
    /\ \E ep \in Endpoints \ {linkClientEp} :
        linkClientEp' = ep
    /\ linkAcked' = FALSE
    /\ UNCHANGED <<bootVars, recVars, linkServerPeer, linkOutage,
                 linkRedials, linkAuthOk, heldVars, ifaceVars, supVars, faults>>

LinkToggleOutage ==
    /\ linkOutage' = ~linkOutage
    /\ UNCHANGED <<bootVars, recVars, linkClientEp, linkServerPeer, linkAcked,
                 linkRedials, linkAuthOk, heldVars, ifaceVars, supVars, faults>>

LinkDeliverRoam ==
    /\ ~linkOutage /\ (linkServerPeer # linkClientEp \/ ~linkAcked)
    /\ linkServerPeer' = linkClientEp
    /\ linkAcked' = TRUE
    /\ UNCHANGED <<bootVars, recVars, linkClientEp, linkOutage, linkRedials, linkAuthOk,
                 heldVars, ifaceVars, supVars, faults>>

----------------------------------------------------------------------------
\* L5 Held: spawn, exit (including at switch boundary!), lend, poll, retire, reconcile.

HeldSpawn(h) ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ supActive \in {"lg", "cand"}
    /\ heldState[h] \in {"none", "retired", "lost"}
    /\ heldState' = [heldState EXCEPT ![h] = "alive"]
    /\ heldHandles' = [heldHandles EXCEPT ![h] = 1]
    /\ heldLentTo' = [heldLentTo EXCEPT ![h] = "none"]
    /\ heldRecEpoch' = [heldRecEpoch EXCEPT ![h] = coreEpoch]
    /\ heldReaps' = [heldReaps EXCEPT ![h] = 0]
    /\ recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.held = recDisk.held \cup {h}]]
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, heldKilledBySwap,
                 heldStaleAdopted, heldLeakedHandle, ifaceVars, supVars, faults>>

HeldLend(h) ==
    /\ supActive \in {"lg", "cand"}
    /\ heldHandles[h] = 1
    /\ heldState[h] \in {"alive", "dead_unreaped", "exited"}
    /\ heldLentTo[h] # supActive
    /\ heldLentTo' = [heldLentTo EXCEPT ![h] = supActive]
    /\ IF heldState[h] = "dead_unreaped"
       THEN /\ heldState' = [heldState EXCEPT ![h] = "exited"]
            /\ heldReaps' = [heldReaps EXCEPT ![h] = heldReaps[h] + 1]
       ELSE UNCHANGED <<heldState, heldReaps>>
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldHandles, heldRecEpoch,
                 heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceVars, supVars, faults>>

HeldExit(h) ==
    /\ heldState[h] = "alive"
    /\ heldState' = [heldState EXCEPT ![h] = "dead_unreaped"]
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldHandles, heldLentTo, heldRecEpoch, heldReaps,
                 heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceVars, supVars, faults>>

HeldPoll(h) ==
    /\ heldState[h] = "dead_unreaped"
    /\ heldState' = [heldState EXCEPT ![h] = "exited"]
    /\ heldReaps' = [heldReaps EXCEPT ![h] = heldReaps[h] + 1]
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldHandles, heldLentTo, heldRecEpoch,
                 heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceVars, supVars, faults>>

HeldRetire(h) ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ heldState[h] \in {"exited", "lost"}
    /\ heldState' = [heldState EXCEPT ![h] = "retired"]
    /\ heldHandles' = [heldHandles EXCEPT ![h] = 0]
    /\ heldLentTo' = [heldLentTo EXCEPT ![h] = "none"]
    /\ recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.held = recDisk.held \ {h}]]
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, heldRecEpoch, heldReaps,
                 heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceVars, supVars, faults>>

HeldReconcile(h) ==
    /\ heldState[h] = "stale"
    /\ IF Mode = "stale_pid_on_restart"
       THEN /\ heldState' = [heldState EXCEPT ![h] = "alive"]
            /\ heldStaleAdopted' = TRUE
            /\ UNCHANGED <<recVars, bootVars, linkVars, heldHandles, heldLentTo, heldRecEpoch,
                         heldReaps, heldKilledBySwap, heldLeakedHandle, ifaceVars, supVars, faults>>
       ELSE /\ heldState' = [heldState EXCEPT ![h] = "lost"]
            /\ UNCHANGED <<recVars, bootVars, linkVars, heldHandles, heldLentTo, heldRecEpoch,
                         heldReaps, heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceVars, supVars, faults>>

----------------------------------------------------------------------------
\* L6 Interface: Rescue chord isolation during live operations.

IfaceSendRescueChord ==
    /\ supActive \in {"lg", "cand"}
    /\ IF Mode = "rescue_leak"
       THEN /\ ifaceRescueLeak' = TRUE
            /\ UNCHANGED <<bootVars, recVars, linkVars, heldVars, ifacePhase, ifaceCompat, ifacePreHelloLeak, supVars, faults>>
       ELSE UNCHANGED vars

----------------------------------------------------------------------------
\* L7 Supervisor: Place, StartSwap, Check, FrameSwitch, Probation, Promote, Rollback, Rescue.

AppPlace(a) ==
    /\ recDisk.state = "ok"
    /\ a \notin appMem /\ a \notin recDisk.shun
    /\ appMem' = appMem \cup {a}
    /\ appDisk' = IF Mode = "noplacesync" THEN appDisk ELSE appDisk \cup {a}
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldVars, ifaceVars,
                 supPhase, supActive, supPresented, supCand, supCandChecked,
                 supCandHbOk, supProbReady, supLgAlive, supLgCrashes, supSwapFromRunning, faults>>

AppFlush ==
    /\ appDisk # appMem
    /\ appDisk' = appMem
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldVars, ifaceVars,
                 appMem, supPhase, supActive, supPresented, supCand, supCandChecked,
                 supCandHbOk, supProbReady, supLgAlive, supLgCrashes, supSwapFromRunning, faults>>

AppUnshun(a) ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ a \in recDisk.shun /\ a # recDisk.lastGood
    /\ supPhase \in {"running", "rescue"}
    /\ recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.shun = recDisk.shun \ {a}]]
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, heldVars, ifaceVars, supVars, faults>>

StartSwap(a) ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ supPhase \in {"running", "rescue"}
    /\ a \in appMem /\ a \notin recDisk.shun /\ a # recDisk.lastGood
    /\ recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.probActive = TRUE, !.probCand = a]]
    /\ supCand' = a
    /\ supPhase' = "checking"
    /\ supCandChecked' = FALSE
    /\ supCandHbOk' = TRUE
    /\ supProbReady' = FALSE
    /\ supSwapFromRunning' = supLgAlive
    /\ ifacePhase' = "awaiting_hello"
    /\ ifaceCompat' = TRUE
    /\ linkRedials' = IF Mode = "redial_link_on_swap" THEN linkRedials + 1 ELSE linkRedials
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkClientEp, linkServerPeer, linkOutage,
                 linkAcked, linkAuthOk, heldVars, ifaceRescueLeak, ifacePreHelloLeak,
                 appMem, appDisk, supActive, supPresented, supLgAlive, supLgCrashes, faults>>

CandCheckPass ==
    /\ supPhase = "checking" /\ supCand # None
    /\ ifacePhase' = "ready"
    /\ ifaceCompat' = TRUE
    /\ supCandChecked' = TRUE
    /\ supPhase' = "readytoswitch"
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldVars, ifaceRescueLeak, ifacePreHelloLeak,
                 appMem, appDisk, supActive, supPresented, supCand, supCandHbOk, supProbReady,
                 supLgAlive, supLgCrashes, supSwapFromRunning, faults>>

CandFailCheck ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ supPhase = "checking" /\ supCand # None
    /\ LET shunId == IF Mode = "shun_last_good" /\ recDisk.lastGood # None THEN recDisk.lastGood ELSE supCand
       IN recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.probActive = FALSE, !.probCand = None, !.shun = recDisk.shun \cup {shunId}]]
    /\ supCand' = None /\ supCandChecked' = FALSE
    /\ ifacePhase' = IF supLgAlive THEN "ready" ELSE "none"
    /\ IF supLgAlive
       THEN /\ supPhase' = "running"
            /\ supActive' = "lg"
            /\ supPresented' = recDisk.lastGood
       ELSE /\ supPhase' = "rescue"
            /\ supActive' = "none"
            /\ supPresented' = None
    /\ supSwapFromRunning' = FALSE
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, heldVars, ifaceCompat,
                 ifaceRescueLeak, ifacePreHelloLeak, appMem, appDisk, supCandHbOk,
                 supProbReady, supLgAlive, supLgCrashes, faults>>

FrameSwitch ==
    /\ ~recWrite.active
    /\ supPhase = "readytoswitch" /\ supCand # None /\ supCandChecked
    /\ supPhase' = "probation"
    /\ supActive' = "cand"
    /\ supPresented' = supCand
    /\ IF Mode = "early_promote"
       THEN recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.lastGood = supCand]]
       ELSE UNCHANGED recWrite
    /\ IF Mode = "kill_held_on_swap" /\ \E h \in HeldSlots : heldState[h] \in {"alive", "dead_unreaped"}
       THEN /\ heldKilledBySwap' = TRUE
            /\ heldState' = [h \in HeldSlots |-> IF heldState[h] \in {"alive", "dead_unreaped"} THEN "exited" ELSE heldState[h]]
            /\ UNCHANGED <<heldHandles, heldLentTo, heldRecEpoch, heldReaps, heldStaleAdopted, heldLeakedHandle>>
       ELSE /\ heldLentTo' = [h \in HeldSlots |-> IF heldLentTo[h] = "lg" THEN "none" ELSE heldLentTo[h]]
            /\ UNCHANGED <<heldState, heldHandles, heldRecEpoch, heldReaps, heldKilledBySwap, heldStaleAdopted, heldLeakedHandle>>
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, ifaceVars,
                 appMem, appDisk, supCand, supCandChecked, supCandHbOk, supProbReady,
                 supLgAlive, supLgCrashes, supSwapFromRunning, faults>>

CandCrashAtBoundary ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ supPhase = "readytoswitch" /\ supCand # None
    /\ LET shunId == IF Mode = "shun_last_good" /\ recDisk.lastGood # None THEN recDisk.lastGood ELSE supCand
       IN recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.probActive = FALSE, !.probCand = None, !.shun = recDisk.shun \cup {shunId}]]
    /\ supCand' = None /\ supCandChecked' = FALSE /\ supSwapFromRunning' = FALSE
    /\ ifacePhase' = IF supLgAlive THEN "ready" ELSE "none"
    /\ IF supLgAlive
       THEN /\ supPhase' = "running" /\ supActive' = "lg" /\ supPresented' = recDisk.lastGood
       ELSE /\ supPhase' = "rescue" /\ supActive' = "none" /\ supPresented' = None
    /\ heldLentTo' = [h \in HeldSlots |-> IF heldLentTo[h] = "cand" THEN "none" ELSE heldLentTo[h]]
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, heldState, heldHandles, heldRecEpoch,
                 heldReaps, heldKilledBySwap, heldStaleAdopted, heldLeakedHandle,
                 ifaceCompat, ifaceRescueLeak, ifacePreHelloLeak, appMem, appDisk,
                 supCandHbOk, supProbReady, supLgAlive, supLgCrashes, faults>>

ProbationAdvance ==
    /\ supPhase = "probation" /\ ~supProbReady /\ supCandHbOk
    /\ supProbReady' = TRUE
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldVars, ifaceVars,
                 appMem, appDisk, supPhase, supActive, supPresented, supCand, supCandChecked,
                 supCandHbOk, supLgAlive, supLgCrashes, supSwapFromRunning, faults>>

Promote ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ supPhase = "probation" /\ supProbReady /\ supCandHbOk
    /\ recWrite' = [active |-> TRUE, op |-> "promote", next |-> [recDisk EXCEPT !.lastGood = supCand, !.probActive = FALSE, !.probCand = None]]
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, heldVars, ifaceVars, supVars, faults>>

CandFailInProbation ==
    /\ ~recWrite.active /\ supPhase = "probation"
    /\ supPhase' = "rollbackpending"
    /\ supCandHbOk' = FALSE
    /\ heldLentTo' = [h \in HeldSlots |-> IF heldLentTo[h] = "cand" THEN "none" ELSE heldLentTo[h]]
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldState, heldHandles, heldRecEpoch, heldReaps,
                 heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceVars,
                 appMem, appDisk, supActive, supPresented, supCand, supCandChecked, supProbReady,
                 supLgAlive, supLgCrashes, supSwapFromRunning, faults>>

LgIdleCrash ==
    /\ supPhase \in {"checking", "readytoswitch", "probation", "rollbackpending"}
    /\ supLgAlive
    /\ IF supPhase = "rollbackpending" /\ Mode = "stale_rollback_lg"
       THEN \* Reproduces the exact bug in supervisor.cpp where rollbackpending skipped lg_pair_ exited!
            UNCHANGED vars
       ELSE /\ supLgAlive' = FALSE
            /\ IF supActive = "lg"
               THEN /\ supActive' = "none" /\ supPresented' = None
               ELSE UNCHANGED <<supActive, supPresented>>
            /\ heldLentTo' = [h \in HeldSlots |-> IF heldLentTo[h] = "lg" THEN "none" ELSE heldLentTo[h]]
            /\ UNCHANGED <<bootVars, recVars, linkVars, heldState, heldHandles, heldRecEpoch, heldReaps,
                         heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceVars,
                         appMem, appDisk, supPhase, supCand, supCandChecked, supCandHbOk,
                         supProbReady, supLgCrashes, supSwapFromRunning, faults>>

FrameRollback ==
    /\ ~recWrite.active /\ recDisk.state = "ok"
    /\ supPhase = "rollbackpending"
    /\ LET shunId == IF Mode = "shun_last_good" /\ recDisk.lastGood # None THEN recDisk.lastGood ELSE supCand
       IN recWrite' = [active |-> TRUE, op |-> "meta", next |-> [recDisk EXCEPT !.probActive = FALSE, !.probCand = None, !.shun = recDisk.shun \cup {shunId}]]
    /\ supCand' = None /\ supCandChecked' = FALSE /\ supProbReady' = FALSE
    /\ IF supLgAlive
       THEN /\ supPhase' = "running"
            /\ supActive' = "lg"
            /\ supPresented' = recDisk.lastGood
            /\ supSwapFromRunning' = FALSE
            /\ UNCHANGED <<supLgCrashes, ifacePhase>>
       ELSE IF ~supSwapFromRunning \/ recDisk.lastGood = None \/ supLgCrashes + 1 >= CrashLimit
            THEN /\ supPhase' = "rescue"
                 /\ supActive' = "none"
                 /\ supPresented' = None
                 /\ supLgCrashes' = IF supLgCrashes < CrashLimit THEN supLgCrashes + 1 ELSE supLgCrashes
                 /\ supSwapFromRunning' = FALSE
                 /\ ifacePhase' = "none"
            ELSE /\ supPhase' = "restarting"
                 /\ supActive' = "none"
                 /\ supPresented' = None
                 /\ supLgCrashes' = supLgCrashes + 1
                 /\ supSwapFromRunning' = FALSE
                 /\ ifacePhase' = "awaiting_hello"
    /\ UNCHANGED <<bootVars, recDisk, recCorruptEver, linkVars, heldVars, ifaceCompat,
                 ifaceRescueLeak, ifacePreHelloLeak, appMem, appDisk, supCandHbOk, supLgAlive, faults>>

LgCrashRunning ==
    /\ supPhase = "running" /\ supLgAlive
    /\ supLgAlive' = FALSE
    /\ supActive' = "none"
    /\ supPresented' = None
    /\ heldLentTo' = [h \in HeldSlots |-> IF heldLentTo[h] = "lg" THEN "none" ELSE heldLentTo[h]]
    /\ IF supLgCrashes + 1 < CrashLimit
       THEN /\ supLgCrashes' = supLgCrashes + 1
            /\ supPhase' = "restarting"
            /\ ifacePhase' = "awaiting_hello"
       ELSE /\ supLgCrashes' = CrashLimit
            /\ supPhase' = "rescue"
            /\ ifacePhase' = "none"
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldState, heldHandles, heldRecEpoch, heldReaps,
                 heldKilledBySwap, heldStaleAdopted, heldLeakedHandle, ifaceCompat,
                 ifaceRescueLeak, ifacePreHelloLeak, appMem, appDisk, supCand, supCandChecked,
                 supCandHbOk, supProbReady, supSwapFromRunning, faults>>

RestartLgReady ==
    /\ supPhase = "restarting"
    /\ recDisk.state = "ok"
    /\ recDisk.lastGood # None /\ recDisk.lastGood \in appDisk /\ recDisk.lastGood \notin recDisk.shun
    /\ supLgAlive' = TRUE
    /\ supActive' = "lg"
    /\ supPresented' = recDisk.lastGood
    /\ supPhase' = "running"
    /\ ifacePhase' = "ready"
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldVars, ifaceCompat, ifaceRescueLeak,
                 ifacePreHelloLeak, appMem, appDisk, supCand, supCandChecked, supCandHbOk,
                 supProbReady, supLgCrashes, supSwapFromRunning, faults>>

\* Stale rollback witness: if Mode = "stale_rollback_lg" and lg died while rollbackpending wasn't tracked,
\* allow simulating the dead presentation transition directly.
WitnessStaleRollbackPresent ==
    /\ Mode = "stale_rollback_lg"
    /\ supPhase = "rollbackpending"
    /\ supLgAlive
    /\ supLgAlive' = FALSE
    /\ supActive' = "lg"
    /\ supPresented' = recDisk.lastGood
    /\ supPhase' = "running"
    /\ supCand' = None
    /\ UNCHANGED <<bootVars, recVars, linkVars, heldVars, ifaceVars, appMem, appDisk,
                 supCandChecked, supCandHbOk, supProbReady, supLgCrashes, supSwapFromRunning, faults>>

----------------------------------------------------------------------------
\* Cross-layer Compound Fault: Core Restart / Power Loss at ANY moment!
\* Hits mid-probation, mid-CoreRecord write, while Held children exist and Link roams.

CoreRestartOrPowerLoss ==
    /\ faults < MaxFaults
    /\ coreEpoch < MaxEpoch
    /\ faults' = faults + 1
    /\ coreEpoch' = coreEpoch + 1
    /\ bootMem' = bootDisk
    /\ appMem' = appDisk
    /\ LET cur == bootCurrent
       IN IF cur \in bootGood /\ cur \in bootDisk /\ cur \notin bootRefused
          THEN /\ coreBuild' = cur
               /\ UNCHANGED <<bootTried, bootRefused>>
          ELSE IF cur \in bootTried /\ cur \notin bootGood
               THEN /\ bootRefused' = bootRefused \cup {cur}
                    /\ coreBuild' = bootFallback
                    /\ UNCHANGED bootTried
               ELSE IF cur \in bootDisk /\ cur \notin bootRefused
                    THEN /\ bootTried' = bootTried \cup {cur}
                         /\ coreBuild' = cur
                         /\ UNCHANGED bootRefused
                    ELSE /\ coreBuild' = bootFallback
                         /\ UNCHANGED <<bootTried, bootRefused>>
    /\ recWrite' = [active |-> FALSE, op |-> "none", next |-> InitRec]
    /\ LET nextDisk ==
           IF recWrite.active /\ Mode = "nodurable_record"
           THEN [recDisk EXCEPT !.state = "torn"]
           ELSE IF recDisk.state # "ok"
                THEN IF Mode = "clobber_corrupt" THEN InitRec ELSE recDisk
                ELSE IF recDisk.probActive
                     THEN LET sid == IF Mode = "shun_last_good" /\ recDisk.lastGood # None THEN recDisk.lastGood ELSE recDisk.probCand
                          IN [recDisk EXCEPT !.probActive = FALSE, !.probCand = None, !.shun = recDisk.shun \cup {sid}]
                     ELSE recDisk
       IN /\ recDisk' = nextDisk
          /\ IF nextDisk.state # "ok" \/ nextDisk.lastGood = None \/ nextDisk.lastGood \notin appDisk \/ nextDisk.lastGood \in nextDisk.shun
             THEN /\ supPhase' = "rescue"
                  /\ ifacePhase' = "none"
             ELSE /\ supPhase' = "restarting"
                  /\ ifacePhase' = "awaiting_hello"
    /\ supActive' = "none" /\ supPresented' = None /\ supCand' = None
    /\ supCandChecked' = FALSE /\ supCandHbOk' = TRUE /\ supProbReady' = FALSE
    /\ supLgAlive' = FALSE /\ supLgCrashes' = 0 /\ supSwapFromRunning' = FALSE
    /\ heldState' = [h \in HeldSlots |->
           IF heldState[h] \in {"alive", "dead_unreaped", "stale"} THEN "stale" ELSE heldState[h]]
    /\ heldHandles' = [h \in HeldSlots |-> 0]
    /\ heldLentTo' = [h \in HeldSlots |-> "none"]
    /\ UNCHANGED <<bootDisk, bootCurrent, bootFallback, bootGood, recCorruptEver,
                 linkVars, heldRecEpoch, heldReaps, heldKilledBySwap, heldStaleAdopted,
                 heldLeakedHandle, ifaceCompat, ifaceRescueLeak, ifacePreHelloLeak, appDisk>>

Next ==
    \/ \E c \in Cores : BootInstall(c)
    \/ BootFlush \/ BootMarkGood
    \/ CommitRecordWrite \/ CorruptRecord
    \/ LinkRoam \/ LinkToggleOutage \/ LinkDeliverRoam
    \/ \E h \in HeldSlots : HeldSpawn(h) \/ HeldLend(h) \/ HeldExit(h) \/ HeldPoll(h) \/ HeldRetire(h) \/ HeldReconcile(h)
    \/ IfaceSendRescueChord
    \/ \E a \in Apps : AppPlace(a) \/ AppUnshun(a) \/ StartSwap(a)
    \/ AppFlush \/ CandCheckPass \/ CandFailCheck \/ FrameSwitch \/ CandCrashAtBoundary
    \/ ProbationAdvance \/ Promote \/ CandFailInProbation \/ LgIdleCrash \/ FrameRollback
    \/ LgCrashRunning \/ RestartLgReady \/ WitnessStaleRollbackPresent
    \/ CoreRestartOrPowerLoss

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Cross-Layer System Invariants

TypeOK ==
    /\ bootDisk \subseteq bootMem /\ bootMem \subseteq Cores
    /\ appDisk \subseteq appMem /\ appMem \subseteq Apps
    /\ recDisk.state \in {"ok", "torn", "corrupt"}
    /\ supPhase \in {"running", "checking", "readytoswitch", "probation", "rollbackpending", "restarting", "rescue"}
    /\ supActive \in {"lg", "cand", "none"}
    /\ coreEpoch \in 1..MaxEpoch
    /\ faults \in 0..MaxFaults

BootLinksValid == bootCurrent \in bootDisk /\ bootFallback \in bootDisk

AtomicRecordOnDisk == recDisk.state # "torn"

NoClobberUnreadableRecord == recCorruptEver => recDisk.state = "corrupt"

LastGoodNotShunned ==
    recDisk.state = "ok" => (recDisk.lastGood = None \/ recDisk.lastGood \notin recDisk.shun)

PlacedValid ==
    recDisk.state = "ok" =>
        /\ (recDisk.lastGood = None \/ recDisk.lastGood \in appDisk)
        /\ (~recDisk.probActive \/ recDisk.probCand \in appDisk)

PresentedSurfaceValid ==
    /\ (supActive = "lg" => (supLgAlive /\ supPresented = recDisk.lastGood /\ supPresented # None))
    /\ (supActive = "cand" => (supCand # None /\ supPresented = supCand /\ ifaceCompat /\ ifacePhase \in {"accepted", "ready"}))
    /\ (supActive = "none" => supPresented = None)

LinkPreservedAcrossSwaps == linkRedials = 0 /\ linkAuthOk

HeldPreservedAcrossSwaps ==
    /\ ~heldKilledBySwap
    /\ ~heldLeakedHandle
    /\ \A h \in HeldSlots : heldReaps[h] <= 1

NoStaleHeldAdopt ==
    /\ ~heldStaleAdopted
    /\ \A h \in HeldSlots : heldState[h] = "alive" => heldRecEpoch[h] = coreEpoch

RescueChordNeverLeaked == ~ifaceRescueLeak /\ ~ifacePreHelloLeak

FallbackNeverRefused == bootFallback \in (bootDisk \cap bootGood) \ bootRefused

RescueBounds == (supPhase = "restarting" \/ supActive = "lg") => supLgCrashes < CrashLimit
=============================================================================
