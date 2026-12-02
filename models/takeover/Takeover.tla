------------------------------ MODULE Takeover ------------------------------
(***************************************************************************)
(* End-to-end takeover composition (docs/roadmap.sexp, `takeover-binding`, *)
(* layer 6 of 6): binds all five layers operating together on one server   *)
(* home across upgrades, drains, post-start crashes, format bumps,         *)
(* process cuts, and old-layout migration:                                 *)
(*                                                                         *)
(*   Layer 1 (StoreLock):  exclusive store lock held while serving or      *)
(*                         draining; shared lock for disk-format checks.   *)
(*   Layer 2 (Placement):  immutable builds placed and verified by hash;   *)
(*                         (current, previous) switched in one rename.     *)
(*   Layer 3 (Handover):   exclusive flock on handover/, durable stage     *)
(*                         records (handover/state), open-turn drain, and  *)
(*                         cut-anywhere resume.                            *)
(*   Layer 4 (Supervision):exclusive flock on supervise/, the stop marker  *)
(*                         (supervise/stopped), seamless drain (75),       *)
(*                         honored stop (0), refusal of a `current` it     *)
(*                         cannot start (3), and any other exit started    *)
(*                         again: nothing puts another build back by       *)
(*                         itself (Glenn, 2026-12-01: "i never asked for   *)
(*                         rollback").                                     *)
(*   Layer 5 (Migration):  one-time ~/.nexus -> ~/.nexus/server move       *)
(*                         refusing live old servers, and disk-format      *)
(*                         reader checks (Store, the multi-hop downgrade). *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    AllowedBuilds,            \* subset of {1, 2, 3}: 1=(3/3), 2=(5/3 compat), 3=(5/5 breaking)
    InitPlaced,               \* subset of AllowedBuilds initially placed
    InitTested,               \* subset of InitPlaced initially tested
    InitCur,                  \* 0 or an element of InitTested
    InitOldLayout,            \* "none", "cold" (~/.nexus files), or "live" (answers server.sock)
    StartupBroken,            \* subset of AllowedBuilds that fail before reaching SERVING
    LateBroken,               \* subset of AllowedBuilds that reach SERVING, then crash later
    Format5Writers,           \* subset of AllowedBuilds that write format-5 records once serving
    MaxHandovers,             \* bound on explicit `handover <target>` commands
    MaxCuts,                  \* bound on mid-handover process kills
    MaxSupDeaths,             \* bound on supervisor process kills
    MaxTurns,                 \* bound on turns / store writes
    MaxStops,                 \* bound on intentional `nexus-server stop` requests
    Bug                       \* "none", or one reversed witness break

ASSUME AllowedBuilds \subseteq {1, 2, 3}
ASSUME InitPlaced \subseteq AllowedBuilds /\ InitTested \subseteq InitPlaced
ASSUME InitCur = 0 \/ InitCur \in InitTested
ASSUME InitOldLayout \in {"none", "cold", "live"}
ASSUME StartupBroken \subseteq AllowedBuilds /\ LateBroken \subseteq AllowedBuilds
ASSUME Format5Writers \subseteq AllowedBuilds
ASSUME Bug \in {"none", "ignore_live_old", "skip_migration", "serve_untested", "drain_cuts_turn", "stop_restarts",
                "drain_stops", "blame_build_for_live_old"}

\* Format table of the three builds:
\*   Build 1: writes 3, reader 3 (base)
\*   Build 2: writes 5, reader 3 (appended fields & unknown change kinds; build 1 still reads its store)
\*   Build 3: writes 5, reader 5 (raises reader floor to 5 once it writes to the store)
Writes(b) == IF b = 1 THEN 3 ELSE 5
Reader(b) == IF b = 3 THEN 5 ELSE 3

Broken == StartupBroken \cup LateBroken

ExitStop == 0
ExitCrash == 1
ExitDrain == 75

NoHState == [stage |-> "none", target |-> 0, previous |-> 0]
DownSrv == [state |-> "down", b |-> 0, turn |-> FALSE, code |-> 0]

VARIABLES
    oldLayout,      \* "none", "cold", or "live"
    migrated,       \* BOOLEAN: old-layout migration completed (or started "none")
    placed,         \* subset of AllowedBuilds in <dir>/builds
    tested,         \* subset of placed with passing test evidence
    cur,            \* 0 or active current build
    prev,           \* 0 or active previous build
    hlock,          \* "none" or "ho": holder of <dir>/handover's flock (the handover CLI, or its resume)
    hstate,         \* durable <dir>/handover/state: [stage, target, previous]
    supLock,        \* BOOLEAN: supervisor holds <dir>/supervise flock
    supPc,          \* "idle", "check", "watch", "reap"
    marked,         \* BOOLEAN: the stop marker <dir>/supervise/stopped is present
    refused,        \* BOOLEAN: supervision refused a `current` it cannot start (exit 3, not restarted)
    srv,            \* [state \in {"down","serving","draining","exited"}, b, turn, code]
    maxReader,      \* 0, 3, or 5: highest reader byte in <dir>/store on disk
    sessions,       \* Nat: durable entries/sessions in <dir>/store
    handovers, cuts, supDeaths, turns, stops

vars == <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
          supLock, supPc, marked, refused, srv, maxReader, sessions,
          handovers, cuts, supDeaths, turns, stops>>

Counts == <<handovers, cuts, supDeaths, turns, stops>>

Init ==
    /\ oldLayout = InitOldLayout
    /\ migrated = (InitOldLayout = "none")
    /\ placed = InitPlaced
    /\ tested = InitTested
    /\ cur = InitCur
    /\ prev = 0
    /\ hlock = "none"
    /\ hstate = NoHState
    /\ supLock = FALSE
    /\ supPc = "idle"
    /\ marked = FALSE
    /\ refused = FALSE
    /\ srv = DownSrv
    /\ maxReader = 0
    /\ sessions = 0
    /\ handovers = 0
    /\ cuts = 0
    /\ supDeaths = 0
    /\ turns = 0
    /\ stops = 0

\* Whether build `b` can open `<dir>/store` and reach SERVING (the store refuses a format newer than `b` reads).
CanServe(b) ==
    /\ b # 0
    /\ (oldLayout = "none" \/ Bug = "skip_migration")
    /\ b \notin StartupBroken
    /\ maxReader <= Writes(b)

-----------------------------------------------------------------------------
(* Layer 5: Old-layout stop & migration                                    *)
-----------------------------------------------------------------------------

OldServerStop ==
    /\ oldLayout = "live"
    /\ oldLayout' = "cold"
    /\ UNCHANGED <<migrated, placed, tested, cur, prev, hlock, hstate,
                   supLock, supPc, marked, refused, srv, maxReader, sessions, Counts>>

Migrate ==
    /\ oldLayout # "none"
    /\ srv.state = "down"
    /\ IF oldLayout = "live" /\ Bug # "ignore_live_old"
       THEN UNCHANGED <<oldLayout, migrated, maxReader, sessions>>
       ELSE /\ oldLayout' = "none"
            /\ migrated' = TRUE
            /\ maxReader' = IF maxReader < 3 THEN 3 ELSE maxReader
            /\ sessions' = IF sessions < 1 THEN 1 ELSE sessions
    /\ UNCHANGED <<placed, tested, cur, prev, hlock, hstate,
                   supLock, supPc, marked, refused, srv, Counts>>

-----------------------------------------------------------------------------
(* Layer 2: Placing builds and choosing the first current build            *)
-----------------------------------------------------------------------------

PlaceBuild(b, isTested) ==
    /\ b \in AllowedBuilds \ placed
    /\ placed' = placed \cup {b}
    /\ tested' = IF isTested THEN tested \cup {b} ELSE tested
    /\ UNCHANGED <<oldLayout, migrated, cur, prev, hlock, hstate,
                   supLock, supPc, marked, refused, srv, maxReader, sessions, Counts>>

SetInitialCurrent(b) ==
    /\ cur = 0
    /\ hlock = "none"
    /\ hstate.stage = "none"
    /\ b \in placed
    /\ (b \in tested \/ Bug = "serve_untested")
    /\ cur' = b
    /\ prev' = 0
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, hlock, hstate,
                   supLock, supPc, marked, refused, srv, maxReader, sessions, Counts>>

-----------------------------------------------------------------------------
(* Layer 3: Handover (`nexus-server handover <target>` & `resume`)         *)
-----------------------------------------------------------------------------

\* The handover clears the stop marker as it begins (noteHandoverStart, handover.cpp Inspect), and the service it starts
\* is no longer a refused one.
HoBegin(t) ==
    /\ handovers < MaxHandovers
    /\ hlock = "none"
    /\ hstate.stage = "none"
    /\ cur # 0
    /\ t \in placed \ {cur}
    /\ (t \in tested \/ Bug = "serve_untested")
    /\ oldLayout = "none"
    \* Forward version rule + Layer 5 multi-hop disk check when downgrading writes:
    /\ Writes(t) >= Reader(cur)
    /\ IF Writes(t) < Writes(cur)
       THEN srv.state \notin {"serving", "draining"} /\ maxReader <= Writes(t)
       ELSE TRUE
    /\ hlock' = "ho"
    /\ hstate' = [stage |-> "draining", target |-> t, previous |-> cur]
    /\ prev' = cur
    /\ cur' = t
    /\ marked' = FALSE
    /\ refused' = FALSE
    /\ handovers' = handovers + 1
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, supLock, supPc,
                   srv, maxReader, sessions, cuts, supDeaths, turns, stops>>

HoResumeAcquire ==
    /\ hlock = "none"
    /\ hstate.stage # "none"
    /\ hlock' = "ho"
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hstate,
                   supLock, supPc, marked, refused, srv, maxReader, sessions, Counts>>

HoDrain ==
    /\ hlock = "ho"
    /\ hstate.stage = "draining"
    /\ IF srv.state = "serving" /\ srv.b # hstate.target
       THEN IF Bug = "drain_cuts_turn"
            THEN \* Faulty: cuts an open turn immediately via stop/kill instead of draining!
                 /\ srv' = IF supLock /\ supPc = "watch"
                           THEN [state |-> "exited", b |-> srv.b, turn |-> FALSE, code |-> ExitDrain]
                           ELSE DownSrv
                 /\ hstate' = [hstate EXCEPT !.stage = "starting"]
            ELSE IF ~srv.turn
                 THEN /\ srv' = IF supLock /\ supPc = "watch"
                                THEN [state |-> "exited", b |-> srv.b, turn |-> FALSE, code |-> ExitDrain]
                                ELSE DownSrv
                      /\ hstate' = [hstate EXCEPT !.stage = "starting"]
                 ELSE \* Open turn: server enters draining and finishes turn before exiting 75!
                      /\ srv' = [srv EXCEPT !.state = "draining"]
                      /\ UNCHANGED hstate
       ELSE IF srv.state = "draining"
            THEN UNCHANGED <<srv, hstate>>
            ELSE /\ UNCHANGED srv
                 /\ hstate' = [hstate EXCEPT !.stage = "starting"]
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock,
                   supLock, supPc, marked, refused, maxReader, sessions, Counts>>

\* The start step clears the stop marker each time it looks (clearStopForStart, handover.cpp Start), then finds the
\* target serving, starts it, or finds it fails before SERVING: the handover then fails and ends, `current` stays the
\* target, and nothing is put back by itself (Handover.tla StartStep; Glenn, 2026-12-01).
HoStart ==
    /\ hlock = "ho"
    /\ hstate.stage = "starting"
    /\ LET rtgt == hstate.target
       IN \/ /\ srv.state = "serving"
             /\ srv.b = rtgt
             /\ UNCHANGED <<srv, maxReader>>
          \/ /\ srv.state = "down"
             /\ IF CanServe(rtgt)
                THEN /\ srv' = [state |-> "serving", b |-> rtgt, turn |-> FALSE, code |-> 0]
                     /\ maxReader' = IF maxReader = 0 THEN 3 ELSE maxReader
                ELSE UNCHANGED <<srv, maxReader>>
    /\ marked' = FALSE
    /\ hstate' = NoHState
    /\ hlock' = "none"
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev,
                   supLock, supPc, refused, sessions, Counts>>

HoCut ==
    /\ hlock = "ho"
    /\ hstate.stage # "none"
    /\ cuts < MaxCuts
    /\ hlock' = "none"
    /\ cuts' = cuts + 1
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hstate,
                   supLock, supPc, marked, refused, srv, maxReader, sessions,
                   handovers, supDeaths, turns, stops>>

-----------------------------------------------------------------------------
(* Layer 1 & Server runtime: turns, format-5 writes, crashes, stops        *)
-----------------------------------------------------------------------------

TurnOpen ==
    /\ srv.state = "serving"
    /\ ~srv.turn
    /\ turns < MaxTurns
    /\ srv' = [srv EXCEPT !.turn = TRUE]
    /\ turns' = turns + 1
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   supLock, supPc, marked, refused, maxReader, sessions,
                   handovers, cuts, supDeaths, stops>>

TurnComplete ==
    /\ srv.state \in {"serving", "draining"}
    /\ srv.turn
    /\ LET nextR == IF srv.b \in Format5Writers /\ Reader(srv.b) > maxReader
                    THEN Reader(srv.b)
                    ELSE IF maxReader = 0 THEN 3 ELSE maxReader
       IN /\ sessions' = sessions + 1
          /\ maxReader' = nextR
          /\ IF srv.state = "draining"
             THEN srv' = IF supLock /\ supPc = "watch"
                         THEN [state |-> "exited", b |-> srv.b, turn |-> FALSE, code |-> ExitDrain]
                         ELSE DownSrv
             ELSE srv' = [srv EXCEPT !.turn = FALSE]
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   supLock, supPc, marked, refused, Counts>>

SrvWriteFormat ==
    /\ srv.state = "serving"
    /\ ~srv.turn
    /\ srv.b \in Format5Writers
    /\ turns < MaxTurns
    /\ LET nextR == IF Reader(srv.b) > maxReader THEN Reader(srv.b)
                    ELSE IF maxReader = 0 THEN 3 ELSE maxReader
       IN /\ sessions' = sessions + 1
          /\ maxReader' = nextR
          /\ turns' = turns + 1
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   supLock, supPc, marked, refused, srv,
                   handovers, cuts, supDeaths, stops>>

SrvLateCrash ==
    /\ srv.state = "serving"
    /\ ~srv.turn
    /\ srv.b \in LateBroken
    /\ srv' = IF supLock /\ supPc = "watch"
              THEN [state |-> "exited", b |-> srv.b, turn |-> FALSE, code |-> ExitCrash]
              ELSE DownSrv
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   supLock, supPc, marked, refused, maxReader, sessions, Counts>>

\* `nexus-server stop`: writes `supervise/stopped` before the server exits 0, so a supervisor that dies before reaping
\* it still honours the stop.
UserStop ==
    /\ stops < MaxStops
    /\ srv.state = "serving"
    /\ ~srv.turn
    /\ (~supLock \/ supPc = "watch")
    /\ hlock = "none"
    /\ hstate.stage = "none"
    /\ marked' = TRUE
    /\ srv' = IF supLock /\ supPc = "watch"
              THEN [state |-> "exited", b |-> srv.b, turn |-> FALSE, code |-> ExitStop]
              ELSE DownSrv
    /\ stops' = stops + 1
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   supLock, supPc, refused, maxReader, sessions,
                   handovers, cuts, supDeaths, turns>>

-----------------------------------------------------------------------------
(* Layer 4: Supervision (`nexus-server supervise`)                         *)
-----------------------------------------------------------------------------

\* The service manager starts `supervise` unless the service is stopped (the marker) or refused (exit 3 is not
\* restarted). It runs `migrateOldLayout` first: a live old server is refused cleanly (exit 1, retried later) and blames
\* no build. "blame_build_for_live_old" refuses `current` instead (exit 3), so the service never comes back.
SupStart ==
    /\ ~supLock
    /\ cur # 0
    /\ (~marked \/ Bug = "stop_restarts")
    /\ ~refused
    /\ IF oldLayout = "live"
       THEN IF Bug = "blame_build_for_live_old"
            THEN /\ refused' = TRUE
                 /\ UNCHANGED <<oldLayout, migrated, supLock, supPc, maxReader, sessions>>
            ELSE IF Bug = "ignore_live_old"
            THEN /\ oldLayout' = "none"
                 /\ migrated' = TRUE
                 /\ maxReader' = IF maxReader < 3 THEN 3 ELSE maxReader
                 /\ sessions' = IF sessions < 1 THEN 1 ELSE sessions
                 /\ supLock' = TRUE
                 /\ supPc' = "check"
                 /\ UNCHANGED refused
            ELSE UNCHANGED <<oldLayout, migrated, supLock, supPc, refused, maxReader, sessions>>
       ELSE /\ IF oldLayout = "cold" /\ Bug # "skip_migration"
               THEN /\ oldLayout' = "none"
                    /\ migrated' = TRUE
                    /\ maxReader' = IF maxReader < 3 THEN 3 ELSE maxReader
                    /\ sessions' = IF sessions < 1 THEN 1 ELSE sessions
               ELSE UNCHANGED <<oldLayout, migrated, maxReader, sessions>>
            /\ supLock' = TRUE
            /\ supPc' = "check"
            /\ UNCHANGED refused
    /\ UNCHANGED <<placed, tested, cur, prev, hlock, hstate, marked, srv, Counts>>

\* Waits out a handover; honours the stop marker; refuses a `current` it cannot start (unless a child serves, which
\* is watched on, Supervision.tla SupCheck); then watches, reaps, drains a stale build, or starts `current`.
SupCheck ==
    /\ supLock
    /\ supPc = "check"
    /\ IF hlock = "ho" \/ hstate.stage # "none"
       THEN UNCHANGED <<supLock, supPc, refused, srv, maxReader>>
       ELSE IF marked /\ Bug # "stop_restarts"
       THEN /\ supLock' = FALSE
            /\ supPc' = "idle"
            /\ UNCHANGED <<refused, srv, maxReader>>
       ELSE IF cur \notin tested /\ Bug # "serve_untested"
       THEN IF srv.state = "serving"
            THEN UNCHANGED <<supLock, supPc, refused, srv, maxReader>>
            ELSE /\ refused' = TRUE
                 /\ supLock' = FALSE
                 /\ supPc' = "idle"
                 /\ UNCHANGED <<srv, maxReader>>
       ELSE IF srv.state = "exited"
       THEN /\ supPc' = "reap"
            /\ UNCHANGED <<supLock, refused, srv, maxReader>>
       ELSE IF srv.state = "serving" /\ srv.b = cur
       THEN /\ supPc' = "watch"
            /\ UNCHANGED <<supLock, refused, srv, maxReader>>
       ELSE IF srv.state = "serving" /\ srv.b # cur
       THEN \* Drain stale serving build before spawning `cur`
            /\ srv' = IF ~srv.turn
                      THEN [state |-> "exited", b |-> srv.b, turn |-> FALSE, code |-> ExitDrain]
                      ELSE [srv EXCEPT !.state = "draining"]
            /\ supPc' = "watch"
            /\ UNCHANGED <<supLock, refused, maxReader>>
       ELSE IF srv.state = "draining"
       THEN /\ supPc' = "watch"
            /\ UNCHANGED <<supLock, refused, srv, maxReader>>
       ELSE \* Spawn `cur`!
            /\ IF CanServe(cur)
               THEN /\ srv' = [state |-> "serving", b |-> cur, turn |-> FALSE, code |-> 0]
                    /\ maxReader' = IF maxReader = 0 THEN 3 ELSE maxReader
                    /\ supPc' = "watch"
               ELSE /\ srv' = [state |-> "exited", b |-> cur, turn |-> FALSE, code |-> ExitCrash]
                    /\ UNCHANGED maxReader
                    /\ supPc' = "reap"
            /\ UNCHANGED <<supLock, refused>>
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate, marked, sessions, Counts>>

SupWatch ==
    /\ supLock
    /\ supPc = "watch"
    /\ \/ /\ srv.state = "exited"
          /\ supPc' = "reap"
          /\ UNCHANGED srv
       \/ /\ srv.state = "down"
          /\ supPc' = "check"
          /\ UNCHANGED srv
       \/ /\ hlock = "none"
          /\ hstate.stage = "none"
          /\ srv.state = "serving"
          /\ srv.b # cur
          /\ srv' = IF ~srv.turn
                    THEN [state |-> "exited", b |-> srv.b, turn |-> FALSE, code |-> ExitDrain]
                    ELSE [srv EXCEPT !.state = "draining"]
          /\ supPc' = IF ~srv.turn THEN "reap" ELSE "watch"
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   supLock, marked, refused, maxReader, sessions, Counts>>

\* Reap: exit 0 marks the stop and ends supervise; 75 checks again at once; any other exit checks again after the
\* backoff, starting `current` again for as long as it runs (`current` never moves by itself).
SupReap ==
    /\ supLock
    /\ supPc = "reap"
    /\ srv.state = "exited"
    /\ srv' = DownSrv
    /\ IF \/ srv.code = ExitStop /\ Bug # "stop_restarts"
          \/ srv.code = ExitDrain /\ Bug = "drain_stops"
       THEN /\ marked' = TRUE
            /\ supLock' = FALSE
            /\ supPc' = "idle"
       ELSE /\ supPc' = "check"
            /\ UNCHANGED <<marked, supLock>>
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   refused, maxReader, sessions, Counts>>

SupDie ==
    /\ supLock
    /\ supDeaths < MaxSupDeaths
    /\ supLock' = FALSE
    /\ supPc' = "idle"
    /\ srv' = IF srv.state \in {"serving", "draining", "exited"} THEN DownSrv ELSE srv
    /\ supDeaths' = supDeaths + 1
    /\ UNCHANGED <<oldLayout, migrated, placed, tested, cur, prev, hlock, hstate,
                   marked, refused, maxReader, sessions, handovers, cuts, turns, stops>>

-----------------------------------------------------------------------------
(* End-state stuttering & Fairness                                         *)
-----------------------------------------------------------------------------

Settled ==
    /\ oldLayout = "none"
    /\ hstate.stage = "none"
    /\ hlock = "none"
    /\ \/ (cur = 0 /\ ~supLock /\ srv.state = "down")
       \/ (marked /\ ~supLock /\ srv.state = "down")
       \/ (refused /\ ~supLock /\ srv.state = "down")
       \/ (srv.state = "serving" /\ ~srv.turn /\ srv.b = cur /\ srv.b \notin Broken)

Done ==
    /\ Settled
    /\ UNCHANGED vars

SupProgress == SupCheck \/ SupWatch \/ SupReap
HoProgress == HoResumeAcquire \/ HoDrain \/ HoStart

Next ==
    \/ OldServerStop
    \/ Migrate
    \/ \E b \in AllowedBuilds : PlaceBuild(b, TRUE) \/ PlaceBuild(b, FALSE) \/ SetInitialCurrent(b) \/ HoBegin(b)
    \/ HoProgress
    \/ HoCut
    \/ TurnOpen
    \/ TurnComplete
    \/ SrvWriteFormat
    \/ SrvLateCrash
    \/ UserStop
    \/ SupStart
    \/ SupProgress
    \/ SupDie
    \/ Done

Spec == Init /\ [][Next]_vars

Fairness ==
    /\ WF_vars(OldServerStop)
    /\ WF_vars(Migrate)
    /\ WF_vars(HoProgress)
    /\ WF_vars(TurnComplete)
    /\ WF_vars(SrvLateCrash)
    /\ WF_vars(SupStart)
    /\ WF_vars(SupProgress)

Live == Spec /\ Fairness

-----------------------------------------------------------------------------
(* Cross-Layer Invariants, Action Properties & Liveness                    *)
-----------------------------------------------------------------------------

TypeOK ==
    /\ oldLayout \in {"none", "cold", "live"}
    /\ migrated \in BOOLEAN
    /\ placed \subseteq AllowedBuilds
    /\ tested \subseteq placed
    /\ cur \in {0} \cup AllowedBuilds
    /\ prev \in {0} \cup AllowedBuilds
    /\ hlock \in {"none", "ho"}
    /\ hstate.stage \in {"none", "switching", "draining", "starting"}
    /\ supLock \in BOOLEAN
    /\ supPc \in {"idle", "check", "watch", "reap"}
    /\ marked \in BOOLEAN
    /\ refused \in BOOLEAN
    /\ srv.state \in {"down", "serving", "draining", "exited"}
    /\ maxReader \in {0, 3, 5}
    /\ sessions \in Nat

\* 1. Action property: while an old pre-StoreLock server answers on ~/.nexus/server.sock, no step migrates, switches or
\* starts a new server until the old server stops first.
LiveOldUntouched ==
    [][(oldLayout = "live") => (~migrated' /\ srv'.state = "down" /\ hstate'.stage = "none")]_vars

\* 2. No server ever serves or drains while unmigrated old-layout state remains in ~/.nexus.
OldMigratedBeforeServe ==
    srv.state \in {"serving", "draining"} => (oldLayout = "none" /\ migrated)

\* 3. The active `cur` build and any serving/draining build always carry passing test evidence.
CurrentAlwaysTested ==
    /\ (cur # 0) => (cur \in tested)
    /\ (srv.state \in {"serving", "draining"}) => (srv.b \in tested /\ srv.b \notin StartupBroken)

\* 4. Neither `cur` nor a running server is ever older than the store's actual reader floor on disk.
NeverIncompatibleCurrent ==
    /\ (cur # 0) => (maxReader <= Writes(cur))
    /\ (srv.state \in {"serving", "draining"}) => (maxReader <= Writes(srv.b))

\* 5. Migrated and committed store sessions never vanish across upgrades, drains or crashes.
SessionsNeverLost ==
    (migrated /\ InitOldLayout # "none") => (sessions >= 1)

\* 6. Action property: an open turn on a non-crashing build is never cut by handover or supervision.
OpenTurnPreserved ==
    [][(srv.state \in {"serving", "draining"} /\ srv.turn /\ srv.b \notin LateBroken /\
        supLock' = supLock) =>
       (srv'.turn \/ sessions' > sessions)]_vars

\* 7. Action property: intentional `stop` (exit 0) leaves the stop marker, and while it holds no supervisor starts
\* unless an explicit handover clears it, and nothing starts a build.
StopHonored ==
    [][
        /\ ((srv.state = "exited" /\ srv.code = ExitStop /\ srv'.state = "down" /\ supDeaths' = supDeaths) => marked')
        /\ ((marked /\ ~supLock /\ hlock = "none" /\ hlock' = "none") => ~supLock')
        /\ ((marked /\ hlock = "none" /\ hlock' = "none" /\ srv.state # "serving") => srv'.state # "serving")
    ]_vars

\* 8. Action property: reaping a `drain` exit (75) never leaves the stop marker.
DrainNeverStops ==
    [][(srv.state = "exited" /\ srv.code = ExitDrain /\ srv'.state = "down" /\ supDeaths' = supDeaths) =>
       ~marked']_vars

\* 9. Liveness: from any cut, crash, old-layout state or broken upgrade, the system settles without spinning: serving a
\* healthy `current`, stopped by the user, refused, idle before a first `current`; or `current` is broken, and it is
\* started again after each exit until a handover puts another build in its place (Supervision.tla SupervisorSettles).
Settles ==
    <>[](\/ Settled
         \/ (oldLayout = "none" /\ hstate.stage = "none" /\ hlock = "none" /\ cur \in Broken))

\* 10. Liveness: once `current` stays a healthy tested build and nobody stops the service, it is served (never kept
\* down because an old server was live when supervision first looked).
HealthyBuild(b) == b # 0 /\ b \in tested /\ b \notin Broken

HealthyCurrentServes ==
    ([](stops = 0) /\ <>[]HealthyBuild(cur)) => <>[](srv.state = "serving" /\ srv.b = cur)

=============================================================================
