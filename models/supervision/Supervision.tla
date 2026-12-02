---------------------------- MODULE Supervision ----------------------------
(***************************************************************************)
(* Supervision: keeping nexus-server running across boots, drain handovers *)
(* (exit 75), intentional stops (exit 0), and a build that exits           *)
(* (src/server/supervision.h, docs/builds.md; docs/roadmap.sexp            *)
(* `takeover-supervision`, layer 4 of 6).                                  *)
(*                                                                         *)
(* Layer 1 (StoreLock.tla) keeps at most one server open on the store;     *)
(* Layer 2 (Placement.tla) keeps placed builds immutable and switches      *)
(* (current, previous) atomically; Layer 3 (Handover.tla) drains the old   *)
(* server and checks that a newly switched build reaches SERVING.          *)
(* Layer 4 sits above them:                                                *)
(*   - `launchd` (macOS LaunchAgent) and `systemd` (Linux/WSL2 user unit)  *)
(*     run the one program in server mode, `<server dir>/current/`         *)
(*     `Nexus.app/Contents/MacOS/Nexus server supervise --dir <dir>`       *)
(*     (`bin/nexus` on Linux); the supervisor starts a build by            *)
(*     `current/bin/nexus-server serve`, which every build has.            *)
(*   - One supervisor runs per server directory under an exclusive OS      *)
(*     flock on `<server dir>/supervise`.                                  *)
(*   - The one durable record is the stop marker `supervise/stopped`       *)
(*     (`marked`).                                                          *)
(*   - Child exit 0 (`nexus-server stop`): the supervisor marks the stop   *)
(*     and ends (0), and the service stays stopped.                        *)
(*   - Child exit 75 (`kDrainExit`): it starts `current` again once        *)
(*     `handover/` is unlocked.                                            *)
(*   - Any other exit: it starts `current` again after a pause, for as     *)
(*     long as it runs. Nothing puts another build back by itself (Glenn,  *)
(*     2026-12-01: "i never asked for rollback"); `nexus-server install    *)
(*     <hash>` does, by hand.                                              *)
(*   - A `current` it cannot start (untested, or one it cannot read or     *)
(*     verify) is refused (exit 3), unless a child serves: refusing ends   *)
(*     its child with it, so the child is watched on (witness              *)
(*     refuse_stops_serving, the code before 2026-11-30).                  *)
(*   - A swap (Handover.tla SrvSwap, docs/builds.md "The swap"): a        *)
(*     handover may replace the serving child's build in place, the same  *)
(*     process exec'ing the target with its drivers. The supervisor judges *)
(*     a stale child by the build the child reports, never by the build it *)
(*     spawned, so it never drains a swapped child serving `current`       *)
(*     (NeverDrainsCurrent). Its start's wait (SupSpawnWait) takes its     *)
(*     child serving whatever build it reports (witness                    *)
(*     spawn_waits_spawned, the code before 2026-11-30).                   *)
(*   - Work (an open turn, a background agent) in a serving child is never *)
(*     cut by the supervisor: a stale child is drained only at a quiet     *)
(*     point. A drain that outlasts its deadline is withdrawn by the       *)
(*     server, and the supervisor watches on (SupNeverCutsWork; witness    *)
(*     drain_kills, the code before 2026-11-30).                           *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    SupActors,                \* supervisor processes, e.g. {"s1", "s2"}
    Builds,                   \* placed builds, e.g. {1, 2, 3}
    Tested,                   \* subset of Builds with passing test evidence
    StartupBroken,            \* subset of Builds that crash before SERVING
    LateBroken,               \* subset of Builds that reach SERVING, then crash later
    Initial,                  \* initial active build
    MaxLockRaces,             \* concurrent second-supervisor start attempts
    MaxSupDeaths,             \* crashes of the supervisor process itself
    MaxHandovers,             \* external `handover <build>` transitions
    MaxStops,                 \* intentional `nexus-server stop` requests
    Swaps,                    \* subset of Builds that take a swap ({} : no handover swaps)
    Unreadable,               \* subset of Builds this supervisor cannot read or verify once current ({} : none)
    Bug                       \* "none", or one reversed witness break

None == "none"
HandoverHolder == "ho"

ExitStop == 0
ExitDrain == 75
ExitCrash == 1

Broken == StartupBroken \cup LateBroken

ASSUME Builds \subseteq 1..3 /\ Tested \subseteq Builds
ASSUME StartupBroken \subseteq Builds /\ LateBroken \subseteq Builds
ASSUME Initial \in Tested
ASSUME Bug \in {"none", "no_sup_lock", "drain_stops", "stop_restarts", "serve_untested", "watch_by_spawned",
                "drain_kills", "spawn_waits_spawned", "refuse_stops_serving"}
ASSUME Swaps \subseteq Builds
ASSUME Unreadable \subseteq Builds

DownChild == [b |-> 0, state |-> "down", code |-> 0]

VARIABLES
    pc,          \* each supervisor actor's next step (matches Options::hook in C++)
    sbuild,      \* each supervisor's build to start (`current` at its last check)
    supLock,     \* holder of `<dir>/supervise` flock, or None
    hlock,       \* `<dir>/handover` flock: HandoverHolder or None
    hTarget,     \* target build of an in-flight external handover (0 when none)
    cur,         \* `builds/active` current build
    prev,        \* `builds/active` previous build (0 when none)
    marked,      \* `supervise/stopped` present
    child,       \* supervised server process: [b, state \in {"down","serving","exited"}, code]
    stopped,     \* TRUE after an intentional `stop` until a new start/handover
    refused,     \* TRUE when supervision refused a `current` it cannot start
    races, supDeaths, handovers, stops,
    work,        \* the serving child holds work (an open turn or a background agent)
    cut,         \* ghost: the supervisor ended a child while it held work
    works        \* how many times work started (bounded: one)

vars == <<pc, sbuild, supLock, hlock, hTarget, cur, prev, marked, child, stopped, refused,
          races, supDeaths, handovers, stops, work, cut, works>>

\* The counters, and the work the child holds (only ChildWorkStart, ChildWorkEnd and SupWatch change those three).
Counts == <<races, supDeaths, handovers, stops, work, cut, works>>

Init ==
    /\ pc = [s \in SupActors |-> "idle"]
    /\ sbuild = [s \in SupActors |-> 0]
    /\ supLock = None
    /\ hlock = None
    /\ hTarget = 0
    /\ cur = Initial
    /\ prev = 0
    /\ marked = FALSE
    /\ child = DownChild
    /\ stopped = FALSE
    /\ refused = FALSE
    /\ races = 0
    /\ supDeaths = 0
    /\ handovers = 0
    /\ stops = 0
    /\ work = FALSE
    /\ cut = FALSE
    /\ works = 0

\* Service manager starts a supervisor when none is running (and service is neither stopped nor refused).
EnsureSup(s) ==
    /\ \A x \in SupActors : pc[x] = "idle"
    /\ ~stopped
    /\ ~refused
    /\ pc' = [pc EXCEPT ![s] = "lock"]
    /\ sbuild' = [sbuild EXCEPT ![s] = 0]
    /\ UNCHANGED <<supLock, hlock, hTarget, cur, prev, marked, child, stopped, refused, Counts>>

\* Concurrent second `supervise` invocation racing on `supLock`.
RaceSupStart(s) ==
    /\ pc[s] = "idle"
    /\ \E x \in SupActors : pc[x] # "idle"
    /\ races < MaxLockRaces
    /\ ~stopped
    /\ ~refused
    /\ pc' = [pc EXCEPT ![s] = "lock"]
    /\ sbuild' = [sbuild EXCEPT ![s] = 0]
    /\ races' = races + 1
    /\ UNCHANGED <<supLock, hlock, hTarget, cur, prev, marked, child, stopped, refused, supDeaths, handovers, stops,
                   work, cut, works>>

SupLockTry(s) ==
    /\ pc[s] = "lock"
    /\ IF Bug = "no_sup_lock"
       THEN /\ pc' = [pc EXCEPT ![s] = "load"]
            /\ UNCHANGED supLock
       ELSE IF supLock = None
       THEN /\ supLock' = s
            /\ pc' = [pc EXCEPT ![s] = "load"]
       ELSE UNCHANGED <<pc, supLock>>
    /\ UNCHANGED <<sbuild, hlock, hTarget, cur, prev, marked, child, stopped, refused, Counts>>

SupLockGiveUp(s) ==
    /\ pc[s] = "lock" /\ supLock # None /\ supLock # s
    /\ pc' = [pc EXCEPT ![s] = "idle"]
    /\ sbuild' = [sbuild EXCEPT ![s] = 0]
    /\ UNCHANGED <<supLock, hlock, hTarget, cur, prev, marked, child, stopped, refused, Counts>>

\* Read `supervise/stopped` under the supervise lock.
SupLoad(s) ==
    /\ pc[s] = "load"
    /\ IF marked /\ Bug # "stop_restarts"
       THEN /\ stopped' = TRUE
            /\ pc' = [pc EXCEPT ![s] = "unlock"]
       ELSE /\ UNCHANGED stopped
            /\ pc' = [pc EXCEPT ![s] = "check"]
    /\ UNCHANGED <<sbuild, supLock, hlock, hTarget, cur, prev, marked, child, refused, Counts>>

\* Check `handover/` lock, the stop marker and `builds/active` before watching, reaping or spawning `cur`.
SupCheck(s) ==
    /\ pc[s] = "check"
    /\ IF hlock # None
       THEN UNCHANGED <<pc, sbuild, stopped, refused>>
       ELSE IF marked /\ Bug # "stop_restarts"
       THEN /\ stopped' = TRUE
            /\ pc' = [pc EXCEPT ![s] = "unlock"]
            /\ UNCHANGED <<sbuild, refused>>
       \* A `current` it cannot start (untested, damaged, or a build newer than this supervisor reads) is refused only
       \* when no child serves, since refusing ends its child (SupUnlock). A child serving is watched on from here,
       \* and a stop still answered. "refuse_stops_serving" (the code before 2026-11-30) refuses with the child serving.
       ELSE IF (cur \notin Tested /\ Bug # "serve_untested") \/ cur \in Unreadable
       THEN IF child.state = "serving" /\ Bug # "refuse_stops_serving"
            THEN UNCHANGED <<pc, sbuild, stopped, refused>>
            ELSE /\ refused' = TRUE
                 /\ pc' = [pc EXCEPT ![s] = "unlock"]
                 /\ UNCHANGED <<sbuild, stopped>>
       ELSE /\ sbuild' = [sbuild EXCEPT ![s] = cur]
            /\ UNCHANGED <<stopped, refused>>
            /\ pc' = [pc EXCEPT ![s] = CASE child.state = "serving" -> "watch"
                                         [] child.state = "exited"  -> "reap"
                                         [] OTHER                   -> "spawn"]
    /\ UNCHANGED <<supLock, hlock, hTarget, cur, prev, marked, child, Counts>>

\* Spawn `<dir>/current/bin/nexus-server serve --dir <dir>`.
\* If `handover` locked or switched `cur` since `check`, re-check before spawning so `sbuild` matches `cur`.
SupSpawn(s) ==
    /\ pc[s] = "spawn"
    /\ child.state = "down"
    /\ IF hlock # None \/ cur # sbuild[s] \/ (marked /\ Bug # "stop_restarts")
       THEN /\ pc' = [pc EXCEPT ![s] = "check"]
            /\ UNCHANGED child
       ELSE IF cur \in StartupBroken
       THEN /\ child' = [b |-> cur, state |-> "exited", code |-> ExitCrash]
            /\ pc' = [pc EXCEPT ![s] = "reap"]
       ELSE /\ child' = [b |-> cur, state |-> "serving", code |-> 0]
            /\ pc' = [pc EXCEPT ![s] = "spawn_wait"]
    /\ UNCHANGED <<sbuild, supLock, hlock, hTarget, cur, prev, marked, stopped, refused, Counts>>

\* The start's wait for its child to serve (PosixChildPort::spawn). A handover may swap the child in place before the
\* wait looks (HandoverSwap needs only a serving child and the handover lock free). The child serving any build it
\* reports is serving, as Watch judges it, and the start goes on to Watch (which reaps a child that has exited since).
\* "spawn_waits_spawned" (the code before 2026-11-30) waits for the build it spawned, and at its limit kills the
\* child, its work with it.
SupSpawnWait(s) ==
    /\ pc[s] = "spawn_wait"
    /\ IF Bug = "spawn_waits_spawned" /\ child.state = "serving" /\ child.b # sbuild[s]
       THEN /\ child' = [b |-> child.b, state |-> "exited", code |-> ExitCrash]
            /\ cut' = (cut \/ work)
            /\ work' = FALSE
            /\ pc' = [pc EXCEPT ![s] = "reap"]
       ELSE /\ pc' = [pc EXCEPT ![s] = "watch"]
            /\ UNCHANGED <<child, cut, work>>
    /\ UNCHANGED <<sbuild, supLock, hlock, hTarget, cur, prev, marked, stopped, refused,
                   races, supDeaths, handovers, stops, works>>

\* Watch running server: transitions to `reap` when the child exits, or drains it if settled `cur` moved away from
\* `child.b` (e.g. a handover that finished while `child` was down).
SupWatch(s) ==
    /\ pc[s] = "watch"
    /\ \/ /\ child.state = "exited"
          /\ pc' = [pc EXCEPT ![s] = "reap"]
          /\ UNCHANGED <<child, cut, work>>
       \/ /\ hlock = None
          /\ child.state = "serving"
          \* Stale by the build the child reports on `status` (obs.build); `watch_by_spawned` judges by the build this
          \* supervisor spawned, which a swap changed in place.
          /\ IF Bug \in {"watch_by_spawned", "drain_kills"} THEN sbuild[s] # cur ELSE child.b # cur
          \* The drain ends the child only at a quiet point: with work open it is withdrawn at its deadline and the
          \* child serves on (no step). `drain_kills` kills a child that still serves at the deadline, its work with it.
          /\ (~work \/ Bug = "drain_kills")
          /\ child' = [b |-> child.b, state |-> "exited", code |-> ExitDrain]
          /\ pc' = [pc EXCEPT ![s] = "reap"]
          /\ cut' = (cut \/ work)
          /\ work' = FALSE
       \* A look during a swap's exec (the control socket gone for that moment) answers as no server: the supervisor
       \* goes back to Check, which waits for the handover lock, then looks at `current` and the child again.
       \/ /\ hlock = HandoverHolder
          /\ child.state = "serving" /\ child.b \in Swaps
          /\ pc' = [pc EXCEPT ![s] = "check"]
          /\ UNCHANGED <<child, cut, work>>
    /\ UNCHANGED <<sbuild, supLock, hlock, hTarget, cur, prev, marked, stopped, refused,
                   races, supDeaths, handovers, stops, works>>

\* Reap exited child and decide: stop (0), start again (75 at once, any other exit after the backoff).
SupReap(s) ==
    /\ pc[s] = "reap"
    /\ child.state = "exited"
    /\ child' = DownChild
    /\ IF \/ child.code = ExitStop /\ Bug # "stop_restarts"
          \/ child.code = ExitDrain /\ Bug = "drain_stops"
       THEN /\ marked' = TRUE
            /\ stopped' = TRUE
            /\ pc' = [pc EXCEPT ![s] = "unlock"]
       ELSE /\ UNCHANGED <<marked, stopped>>
            /\ pc' = [pc EXCEPT ![s] = IF child.code \in {ExitStop, ExitDrain} THEN "check" ELSE "backoff"]
    /\ UNCHANGED <<sbuild, supLock, hlock, hTarget, cur, prev, refused, Counts>>

SupBackoff(s) ==
    /\ pc[s] = "backoff"
    /\ pc' = [pc EXCEPT ![s] = "check"]
    /\ UNCHANGED <<sbuild, supLock, hlock, hTarget, cur, prev, marked, child, stopped, refused, Counts>>

\* The supervisor ends: its process exits, and the child it started or adopted ends with it, reaped (~PosixChildPort).
SupUnlock(s) ==
    /\ pc[s] = "unlock"
    /\ supLock' = IF supLock = s THEN None ELSE supLock
    /\ pc' = [pc EXCEPT ![s] = "idle"]
    /\ sbuild' = [sbuild EXCEPT ![s] = 0]
    /\ LET ends == supLock = s /\ child.state = "serving" IN
       /\ child' = IF supLock = s THEN DownChild ELSE child
       /\ cut' = (cut \/ (ends /\ work))
       /\ work' = (work /\ ~ends)
    /\ UNCHANGED <<hlock, hTarget, cur, prev, marked, stopped, refused, races, supDeaths, handovers, stops, works>>

\* Supervisor process itself dies (e.g. SIGKILL); OS releases locks and its child ends with it; service manager
\* restarts a fresh supervisor reading `supervise/stopped` from disk.
SupDie(s) ==
    /\ pc[s] # "idle"
    /\ supDeaths < MaxSupDeaths
    /\ pc' = [pc EXCEPT ![s] = "idle"]
    /\ supLock' = IF supLock = s THEN None ELSE supLock
    /\ child' = IF supLock = s THEN DownChild ELSE child
    /\ supDeaths' = supDeaths + 1
    /\ sbuild' = [sbuild EXCEPT ![s] = 0]
    /\ UNCHANGED <<hlock, hTarget, cur, prev, marked, stopped, refused, races, handovers, stops, work, cut, works>>

\* A serving `LateBroken` build crashes after starting.
ChildLateCrash ==
    /\ child.state = "serving"
    /\ child.b \in LateBroken
    /\ child' = [b |-> child.b, state |-> "exited", code |-> ExitCrash]
    /\ UNCHANGED <<pc, sbuild, supLock, hlock, hTarget, cur, prev, marked, stopped, refused, Counts>>

\* Work opens in the serving child (once), and ends.
ChildWorkStart ==
    /\ child.state = "serving" /\ ~work /\ works < 1
    /\ work' = TRUE /\ works' = works + 1
    /\ UNCHANGED <<pc, sbuild, supLock, hlock, hTarget, cur, prev, marked, child, stopped, refused,
                   races, supDeaths, handovers, stops, cut>>

ChildWorkEnd ==
    /\ work /\ work' = FALSE
    /\ UNCHANGED <<pc, sbuild, supLock, hlock, hTarget, cur, prev, marked, child, stopped, refused,
                   races, supDeaths, handovers, stops, cut, works>>

\* Intentional `nexus-server stop` on `server.sock`: writes `supervise/stopped` before the server exits 0 so even if
\* the supervisor dies before reaping the child, a restarted supervisor honors the stop!
UserStop ==
    /\ stops < MaxStops
    /\ child.state = "serving"
    /\ hlock = None
    /\ child' = [b |-> child.b, state |-> "exited", code |-> ExitStop]
    /\ marked' = TRUE
    /\ stops' = stops + 1
    /\ UNCHANGED <<pc, sbuild, supLock, hlock, hTarget, cur, prev, stopped, refused, races, supDeaths, handovers,
                   work, cut, works>>

\* External `nexus-server handover <t>`: acquires `hlock`, clears the stop marker, drains running child
\* (ExitDrain = 75), switches `(cur, prev)` (or leaves `cur` unchanged if `t \in StartupBroken`, matching Layer 3
\* Handover), and releases `hlock`.
HandoverBegin(t) ==
    /\ handovers < MaxHandovers
    /\ hlock = None
    /\ t \in Builds
    /\ (t \in Tested \/ Bug = "serve_untested")
    /\ hlock' = HandoverHolder
    /\ hTarget' = t
    /\ stopped' = FALSE
    /\ refused' = FALSE
    /\ marked' = FALSE
    /\ handovers' = handovers + 1
    /\ IF child.state = "serving" /\ child.b # t
       THEN child' = [b |-> child.b, state |-> "exited", code |-> ExitDrain]
       ELSE UNCHANGED child
    /\ UNCHANGED <<pc, sbuild, supLock, cur, prev, races, supDeaths, stops, work, cut, works>>

HandoverFinish ==
    /\ hlock = HandoverHolder
    /\ LET t == hTarget IN
       IF t \in StartupBroken \/ cur = t
       THEN UNCHANGED <<cur, prev>>
       ELSE /\ prev' = cur
            /\ cur' = t
    /\ hlock' = None
    /\ hTarget' = 0
    /\ UNCHANGED <<pc, sbuild, supLock, marked, child, stopped, refused, Counts>>

\* An external `handover <t>` that swaps (Handover.tla SrvSwap): the serving child, a build that takes a swap, execs
\* `t` in place under the handover lock. The same process serves `t`, or (`t` broken at startup) crashes once exec'd.
\* HandoverFinish then switches `builds/active` as for any handover.
HandoverSwap(t) ==
    /\ handovers < MaxHandovers
    /\ hlock = None
    /\ t \in Tested /\ t \in Swaps
    /\ child.state = "serving" /\ child.b \in Swaps /\ child.b # t
    /\ hlock' = HandoverHolder
    /\ hTarget' = t
    /\ stopped' = FALSE
    /\ refused' = FALSE
    /\ marked' = FALSE
    /\ handovers' = handovers + 1
    /\ child' = IF t \in StartupBroken
                THEN [b |-> t, state |-> "exited", code |-> ExitCrash]
                ELSE [b |-> t, state |-> "serving", code |-> 0]
    /\ UNCHANGED <<pc, sbuild, supLock, cur, prev, races, supDeaths, stops, work, cut, works>>

SupStep(s) ==
    \/ SupLockTry(s) \/ SupLockGiveUp(s) \/ SupLoad(s) \/ SupCheck(s)
    \/ SupSpawn(s) \/ SupSpawnWait(s) \/ SupWatch(s) \/ SupReap(s) \/ SupBackoff(s) \/ SupUnlock(s)

AnyEnsureSup == \E s \in SupActors : EnsureSup(s)

Done ==
    /\ \A s \in SupActors : pc[s] \in {"idle", "watch"}
    /\ hlock = None
    /\ (stopped \/ refused \/ (child.state = "serving" /\ child.b = cur /\ child.b \notin Broken))
    /\ UNCHANGED vars

Next ==
    \/ AnyEnsureSup
    \/ \E s \in SupActors : RaceSupStart(s) \/ SupStep(s) \/ SupDie(s)
    \/ ChildLateCrash
    \/ ChildWorkStart \/ ChildWorkEnd
    \/ UserStop
    \/ \E t \in Builds : HandoverBegin(t) \/ HandoverSwap(t)
    \/ HandoverFinish
    \/ Done

Spec == Init /\ [][Next]_vars

Live ==
    /\ Spec
    /\ WF_vars(AnyEnsureSup)
    /\ (\A s \in SupActors : WF_vars(SupStep(s)))
    /\ WF_vars(HandoverFinish)
    /\ WF_vars(ChildLateCrash)
    /\ WF_vars(ChildWorkEnd)

-----------------------------------------------------------------------------
\* Properties

AllPcs == {"idle", "lock", "load", "check", "spawn", "spawn_wait", "watch", "reap", "backoff", "unlock"}

TypeOK ==
    /\ pc \in [SupActors -> AllPcs]
    /\ supLock \in SupActors \cup {None}
    /\ hlock \in {HandoverHolder, None}
    /\ cur \in Builds
    /\ prev \in Builds \cup {0}
    /\ marked \in BOOLEAN
    /\ child.b \in Builds \cup {0}
    /\ child.state \in {"down", "serving", "exited"}
    /\ stopped \in BOOLEAN
    /\ refused \in BOOLEAN

\* At most one supervisor runs past `"lock"`, and that actor holds `supLock`.
OneSupervisor ==
    /\ Cardinality({s \in SupActors : pc[s] \notin {"idle", "lock"}}) <= 1
    /\ \A s \in SupActors : pc[s] \notin {"idle", "lock"} => supLock = s

\* `current` is always a tested build.
CurrentTested == cur \in Tested

\* Reaping an intentional `stop` (0) marks the service `stopped`, and while the marker holds no child spawns (even
\* across supervisor restarts!). A supervisor that ends (SupUnlock) reaps its child with its exit, as one that dies
\* does: that is no reap of a stop.
StopStaysStopped ==
    [][
        /\ ((child.state = "exited" /\ child.code = ExitStop /\ child'.state = "down" /\ supDeaths' = supDeaths
             /\ \A s \in SupActors : ~(pc[s] = "unlock" /\ pc'[s] = "idle")) => stopped')
        /\ ((marked /\ marked' /\ child.state = "down") => child'.state = "down")
    ]_vars

\* Reaping a `drain` exit (75) never marks the service `stopped`.
DrainRestartsCurrent ==
    [][(child.state = "exited" /\ child.code = ExitDrain /\ child'.state = "down" /\ supDeaths' = supDeaths) => ~stopped']_vars

\* Supervision settles without spinning: serving a healthy tested build, intentionally stopped, or refused; or
\* `current` is broken, and it is started again after each exit until a handover puts another build in its place.
SupervisorSettles ==
    <>[](
        /\ hlock = None
        /\ \/ cur \in Broken
           \/ (child.state = "serving" /\ child.b = cur /\ cur \in Tested)
           \/ (stopped /\ child.state = "down" /\ \A s \in SupActors : pc[s] = "idle")
           \/ (refused /\ child.state = "down" /\ \A s \in SupActors : pc[s] = "idle")
    )

\* A supervisor never drains a child that serves `current`: after a swap the child serves the build the handover made
\* current, though it is not the build this supervisor spawned, and draining it would end the work the swap kept.
NeverDrainsCurrent ==
    [][\A s \in SupActors :
         (pc[s] = "watch" /\ pc'[s] = "reap" /\ child.state = "serving" /\ child'.code = ExitDrain) => child.b # cur]_vars

\* The supervisor never ends a child while it holds work: a drain ends it only at a quiet point, and one that outlasts
\* its deadline is withdrawn, the child serving on (the studio, 2026-11-30: a supervisor's drain of a swapped server
\* ended in a SIGKILL of it and every turn in it).
SupNeverCutsWork == ~cut

=============================================================================
