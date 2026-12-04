------------------------------ MODULE Handover ------------------------------
(***************************************************************************)
(* Handover: a placed build replaces the running server under an OS lock,  *)
(* with durable step-by-step state on disk so a handover cut anywhere      *)
(* resumes from what is on disk (src/server/handover.h, docs/builds.md;    *)
(* docs/roadmap.sexp `takeover-handover`, layer 3 of 6).                   *)
(*                                                                         *)
(* Layer 1 (StoreLock.tla) ensures at most one server holds the store;     *)
(* Layer 2 (Placement.tla) ensures placed builds are immutable, verified,  *)
(* and switched atomically as a (current, previous) pair. Layer 3 sits     *)
(* cleanly on top of both:                                                 *)
(*   - One handover runs at a time, enforced by an exclusive OS flock on   *)
(*     `<server dir>/handover` (store/fs.h: unlockable_filesystem and      *)
(*     locks_kept checked, released by the OS however the process ends).   *)
(*   - Before switching `builds/active` or touching the running server,    *)
(*     the handover writes `<server dir>/handover/state` through a synced  *)
(*     temporary file (`.state-*`), renames it over `state`, and syncs the *)
(*     `handover/` directory: target, previous (the last serving build),   *)
(*     and stage (`switching`, `draining`, `starting`, `rolling-back`).    *)
(*   - Any actor acquiring the handover lock settles `handover/`, removes  *)
(*     `.state-*` leftovers, and if `handover/state` is present, finishes  *)
(*     resuming that interrupted handover before starting any new one, so  *)
(*     `previous` (the last known good build) is never overwritten by a    *)
(*     broken build that never served.                                     *)
(*   - A server that knows `drain` exits only at a quiet point: no open    *)
(*     turn, no driver starting one, and no background agent running in   *)
(*     any session (srv.turn and srv.agents). Work still running when its  *)
(*     drain deadline passes is never cut: the server withdraws the drain  *)
(*     and serves on, and the handover rolls `builds/active` back to the   *)
(*     build still serving and ends deferred. Only the operator's explicit *)
(*     `handover <build> --interrupt` (verb "to!") stops a server whose    *)
(*     drain was withdrawn. A server from before `drain` (`LegacyBuild`)   *)
(*     is stopped with `stop`.                                             *)
(*   - If the target build fails to serve in time, handover records        *)
(*     `rolling-back`, switches `builds/active` back to `previous`, starts *)
(*     `previous` until it serves, and only then removes `handover/state`. *)
(*   - Where a launchd agent runs the server (`Agent`, server/launch_agent.h)*)
(*     a handover command never forks the server: it kickstarts the agent, *)
(*     whose supervisor (`Sup`) resumes `handover/state` under the lock    *)
(*     and forks the build itself. So the command, its stage `starting` or *)
(*     `rolling-back` durable, hands the lock to that supervisor and waits *)
(*     for `handover/state` to clear (pc "await"). Holding the lock while  *)
(*     it waits (Bug "hold_lock_start", the code before 2026-11-29) leaves *)
(*     the supervisor paused on the lock: the start and then the rollback  *)
(*     time out (StartServes).                                             *)
(*   - A handover's stop is `handover-stop`: the server exits 75 and       *)
(*     leaves `supervise/stopped` alone; each start clears the marker, and *)
(*     the supervisor never lets it hold over an unfinished handover.      *)
(*     Plain `stop` (Bug "stop_marks", the studio, 2026-11-29) wrote it:   *)
(*     the supervisor exited `stopped` and nothing served                  *)
(*     (ServingOrRestarting). `--interrupt` stops a draining server once   *)
(*     its short grace passes, not at the drain's 10-minute deadline.      *)
(*   - A swap (docs/builds.md "The swap"): where the running build and the *)
(*     target both take a swap (`Swaps`), the handover asks the server to *)
(*     swap instead of draining it. The server, at the end of a round of   *)
(*     its loop, writes what it holds of its drivers and services to a     *)
(*     record and execs the target's binary in place: same process, same   *)
(*     store lock, same children, same login session. The new image adopts *)
(*     the drivers it is handed, so a turn in progress and its background  *)
(*     agents run on untouched (SwapKeepsWork); nothing is written to a    *)
(*     driver again (PromptOnce) and nothing the person did not do is      *)
(*     shown as theirs, such as a model switch (NothingAsPerson). The     *)
(*     launch agent's supervisor sees its child go on serving and does     *)
(*     nothing. A swap the server refuses (no swap point, exec failed, the *)
(*     new image refused the record and exec'd back) leaves the old build  *)
(*     serving with its work, and the handover is deferred. A target that  *)
(*     crashes once exec'd cuts the work as a crash does (the one way a    *)
(*     swap cuts: NeverCutsWork's exemption), and the handover starts and  *)
(*     rolls back as for any target that fails. A target that does not     *)
(*     take a swap is never swapped to (swap_to_older: its image would      *)
(*     leave the drivers it was handed running with no server, and start   *)
(*     new ones beside them, NoOrphanDriver); it is drained.               *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    Actors,       \* processes running `handover <build>` or `handover resume`
    Builds,       \* builds placed under builds/ (e.g. {1, 2, 3})
    Tested,       \* subset of Builds whose test evidence passed
    Broken,       \* subset of Builds that fail to serve when started
    Initial,      \* build current at the start (in Tested \ Broken)
    StartSrv,     \* build serving at the start: Initial, LegacyBuild, or 0
    MaxOps,       \* commands each actor starts
    MaxCrashes,   \* machine power-cut crashes
    MaxDeaths,    \* actors killed (SIGKILL)
    MaxTurns,     \* AI work begun on the running server: turns opened and background agents started
    Agent,        \* TRUE: a launchd agent's supervisor (Sup) runs the server, and only it forks one
    MaxStops,     \* the person's `nexus-server stop` (PersonStop): an intentional stop, which writes supervise/stopped
    Swaps,        \* subset of Builds that take a swap: a server of one swaps, and one exec'd adopts what it is handed
                  \* (the `server-swap` format in docs/builds.md); {} is every build before the swap
    SupReads,     \* subset of Builds the launch agent's running supervisor can read (Builds: all; with Agent only)
    Bug           \* "none", or one reversed witness's break

LegacyBuild == 9
None == "none"
\* The supervisor the launch agent runs (`nexus-server supervise`): it resumes `handover/state` whenever the handover
\* lock is free (supervision.cpp Check: resumeIfNeeded), or starts `current` when no server runs, through the same
\* steps as `handover resume`, forking the server itself because it is the agent's own job.
Sup == "sup"
Procs == IF Agent THEN Actors \cup {Sup} ELSE Actors
Fids == 1..5

ASSUME Builds \subseteq 1..3 /\ Tested \subseteq Builds /\ Broken \subseteq Builds
ASSUME Initial \in (Tested \ Broken)
ASSUME StartSrv \in {0, Initial, LegacyBuild}
ASSUME Agent \in BOOLEAN /\ Sup \notin Actors
ASSUME Swaps \subseteq Builds
ASSUME SupReads \subseteq Builds
ASSUME Bug \in {"none", "no_lock", "no_sync", "in_memory_only", "overwrite_prev",
                "no_rollback", "stop_cuts", "no_drain_deadline", "allow_untested", "serve_broken",
                "cut_at_deadline", "agents_ignored", "defer_stops", "hold_lock_start", "stop_marks",
                "swap_drops", "swap_resends", "swap_as_person", "swap_to_older", "swap_keeps_drain",
                "interrupt_swaps", "swap_present_first", "swap_refused_ends", "starter_unread",
                "await_superseded_fails", "held_is_gap"}

Stages == {"switching", "draining", "starting", "rolling-back"}
\* "to!" is `handover <build> --interrupt`: the operator's override, which may stop work a withdrawn drain left running.
Verbs == {"to", "to!", "resume"}
IsTo(v) == v \in {"to", "to!"}

FreeFile == [kind |-> "free", target |-> 0, prev |-> 0, stage |-> "switching"]
\* `to`: the build a swap was asked to (0: none asked); `sent`: how many times the open turn's prompt has been written
\* to a driver (a ghost: PromptOnce).
DownSrv == [b |-> 0, draining |-> FALSE, turn |-> FALSE, agents |-> FALSE, late |-> FALSE, to |-> 0, sent |-> 0]
UpSrv(b) == [b |-> b, draining |-> FALSE, turn |-> FALSE, agents |-> FALSE, late |-> FALSE, to |-> 0, sent |-> 0]

\* The running server may be swapped to `t`: both its build and `t` take a swap (swap_to_older: `t` need not).
Swappable(s, t) == s.b \in Swaps /\ s.b # t /\ (t \in Swaps \/ Bug = "swap_to_older")

\* The server holds work: an open turn (or a driver starting one) or a background agent in some session
\* (Drivers::busy, from each session's Supervisor::holdsWork).
Work(s) == s.turn \/ s.agents
\* When a draining server may exit (server/drain.h drainVerdict): at a quiet point. The witnesses put back what the
\* server did before: cut_at_deadline exits at the deadline whatever runs, agents_ignored counts only the open turn.
ExitReady(s) ==
    CASE Bug = "cut_at_deadline" -> ~Work(s) \/ s.late
      [] Bug = "agents_ignored"  -> ~s.turn
      [] OTHER                   -> ~Work(s)

\* Names in `<server dir>/handover`: SName is `state`, TName(f) is `.state-<f>`.
SName == [k |-> "s", f |-> 0]
TName(f) == [k |-> "t", f |-> f]
NoName == [k |-> "-", f |-> 0]

VARIABLES
    pc,       \* each actor's next step (matches Options::hook in C++)
    verb,     \* "to", "to!" (with --interrupt) or "resume"
    tgt,      \* requested build for "to" (0 for "resume")
    rtgt,     \* active handover's target build
    rprev,    \* active handover's rollback build (0 when none)
    didOwn,   \* true once this actor's own requested target is underway or done
    wf,       \* file id in handover/ for an in-flight state write
    lock,     \* holder of handover/'s exclusive flock, or None
    cur,      \* builds/active current build
    prev,     \* builds/active previous build (0 when none)
    hf,       \* handover/ files now
    hfd,      \* handover/ files as last fsync'd
    hdir,     \* handover/ directory entries now: name -> file id
    hdirD,    \* handover/ directory entries as last fsync'd
    hpend,    \* pending directory operations since last sync_dir("handover")
    srv,      \* running server: [b, draining, turn, agents, late]
    failed,   \* each command's outcome: TRUE once it ended with neither its target nor its previous build serving
    stopMark, \* `<dir>/supervise/stopped` (durable): "none", or present, with who wrote it as a ghost: "person" (their
              \* `nexus-server stop`) or "handover" (a handover's stop, Bug "stop_marks" only)
    ops, crashes, deaths, turns, stops,
    asPerson, \* ghost: something the person did not do was shown in a conversation as theirs (a /model the swap sent)
    orphan    \* ghost: a driver runs that no server holds (handed to an image that did not adopt it)

vars == <<pc, verb, tgt, rtgt, rprev, didOwn, wf, lock, cur, prev,
          hf, hfd, hdir, hdirD, hpend, srv, failed, stopMark, ops, crashes, deaths, turns, stops, asPerson, orphan>>

\* The ghosts and the person's stop: only PersonStop and SrvSwap change them.
Marks == <<stopMark, stops, asPerson, orphan>>

Remove(d, n) == [m \in DOMAIN d \ {n} |-> d[m]]
Add(d, n, f) == (n :> f) @@ d

Op(from, to, f) == [from |-> from, to |-> to, f |-> f]
ApplyD(d, o) == LET r == IF o.from # NoName THEN Remove(d, o.from) ELSE d
                IN IF o.to # NoName THEN Add(r, o.to, o.f) ELSE r

RECURSIVE Replay(_, _)
Replay(d, s) == IF s = <<>> THEN d ELSE Replay(ApplyD(d, Head(s)), Tail(s))

RECURSIVE Pick(_, _, _)
Pick(s, keep, i) ==
    IF i > Len(s) THEN <<>>
    ELSE (IF i \in keep THEN <<s[i]>> ELSE <<>>) \o Pick(s, keep, i + 1)

ChangeH(o) ==
    /\ hdir' = ApplyD(hdir, o)
    /\ hpend' = Append(hpend, o)

\* Syncing `handover/` commits pending directory ops and reclaims unreferenced inodes.
SyncH ==
    /\ hdirD' = hdir
    /\ hpend' = <<>>
    /\ LET live == {hdir[n] : n \in DOMAIN hdir} IN
       /\ hf' = [x \in Fids |-> IF x \in live THEN hf[x] ELSE FreeFile]
       /\ hfd' = [x \in Fids |-> IF x \in live THEN hfd[x] ELSE FreeFile]

UsedFids ==
    {hdir[n] : n \in DOMAIN hdir}
    \cup {hdirD[n] : n \in DOMAIN hdirD}
    \cup {hpend[i].f : i \in 1..Len(hpend)}

FreeFids == Fids \ UsedFids
PickFreeFid == CHOOSE f \in FreeFids : \A g \in FreeFids : f <= g

HasLeftover == \E n \in DOMAIN hdir : n.k = "t"

HasState == SName \in DOMAIN hdir
StateRec == hf[hdir[SName]]

Init ==
    /\ pc = [a \in Procs |-> "idle"]
    /\ verb = [a \in Procs |-> "resume"]
    /\ tgt = [a \in Procs |-> 0]
    /\ rtgt = [a \in Procs |-> 0]
    /\ rprev = [a \in Procs |-> 0]
    /\ didOwn = [a \in Procs |-> FALSE]
    /\ wf = [a \in Procs |-> 0]
    /\ lock = None
    /\ cur = Initial
    /\ prev = 0
    /\ hf = [f \in Fids |-> FreeFile]
    /\ hfd = hf
    /\ hdir = [n \in {} |-> 0]
    /\ hdirD = hdir
    /\ hpend = <<>>
    /\ srv = IF StartSrv = 0 THEN DownSrv ELSE UpSrv(StartSrv)
    /\ failed = [a \in Procs |-> FALSE]
    /\ stopMark = "none"
    /\ stops = 0
    /\ asPerson = FALSE
    /\ orphan = FALSE
    /\ ops = [a \in Procs |-> 0]
    /\ crashes = 0
    /\ deaths = 0
    /\ turns = 0

ResetLocals(a) ==
    /\ verb' = [verb EXCEPT ![a] = "resume"]
    /\ tgt' = [tgt EXCEPT ![a] = 0]
    /\ rtgt' = [rtgt EXCEPT ![a] = 0]
    /\ rprev' = [rprev EXCEPT ![a] = 0]
    /\ didOwn' = [didOwn EXCEPT ![a] = FALSE]
    /\ wf' = [wf EXCEPT ![a] = 0]

ResetAll ==
    /\ verb' = [a \in Procs |-> "resume"]
    /\ tgt' = [a \in Procs |-> 0]
    /\ rtgt' = [a \in Procs |-> 0]
    /\ rprev' = [a \in Procs |-> 0]
    /\ didOwn' = [a \in Procs |-> FALSE]
    /\ wf' = [a \in Procs |-> 0]

HDisk == <<hf, hfd, hdir, hdirD, hpend>>
Locals == <<verb, tgt, rtgt, rprev, didOwn, wf>>
Tallies == <<ops, crashes, deaths, turns>>
Counts == <<failed, Tallies>>

\* Start a handover command: `handover <t>` (v = "to"), `handover <t> --interrupt` (v = "to!") or `handover resume`
\* (v = "resume", t = 0).
Start(a, v, t) ==
    /\ pc[a] = "idle" /\ ops[a] < MaxOps
    /\ IsTo(v) => t \in Builds
    /\ v = "resume" => t = 0
    /\ pc' = [pc EXCEPT ![a] = "lock"]
    /\ verb' = [verb EXCEPT ![a] = v]
    /\ tgt' = [tgt EXCEPT ![a] = t]
    /\ rtgt' = [rtgt EXCEPT ![a] = 0]
    /\ rprev' = [rprev EXCEPT ![a] = 0]
    /\ didOwn' = [didOwn EXCEPT ![a] = FALSE]
    /\ wf' = [wf EXCEPT ![a] = 0]
    /\ ops' = [ops EXCEPT ![a] = @ + 1]
    /\ failed' = [failed EXCEPT ![a] = FALSE]
    /\ UNCHANGED <<lock, cur, prev, HDisk, srv, crashes, deaths, turns>>
    /\ UNCHANGED Marks

\* Acquire exclusive flock on `<server dir>/handover`.
LockTry(a) ==
    /\ pc[a] = "lock"
    /\ IF Bug = "no_lock"
       THEN /\ pc' = [pc EXCEPT ![a] = "settle"]
            /\ UNCHANGED lock
       ELSE IF lock = None
       THEN /\ lock' = a
            /\ pc' = [pc EXCEPT ![a] = "settle"]
       ELSE UNCHANGED <<pc, lock>>
    /\ UNCHANGED <<Locals, cur, prev, HDisk, srv, Counts>>
    /\ UNCHANGED Marks

LockGiveUp(a) ==
    /\ pc[a] = "lock" /\ lock # None /\ lock # a
    /\ pc' = [pc EXCEPT ![a] = "idle"]
    /\ ResetLocals(a)
    /\ UNCHANGED <<lock, cur, prev, HDisk, srv, Counts>>
    /\ UNCHANGED Marks

\* Settle `handover/` by syncing the directory before judging leftovers or reading `state`.
Settle(a) ==
    /\ pc[a] = "settle"
    /\ SyncH
    /\ pc' = [pc EXCEPT ![a] = IF HasLeftover THEN "clean" ELSE "inspect"]
    /\ UNCHANGED <<Locals, lock, cur, prev, hdir, srv, Counts>>
    /\ UNCHANGED Marks

\* Remove `.state-*` leftovers left by an interrupted write.
CleanOne(a) ==
    /\ pc[a] = "clean"
    /\ IF HasLeftover
       THEN \E n \in DOMAIN hdir :
              /\ n.k = "t"
              /\ ChangeH(Op(n, NoName, 0))
              /\ pc' = [pc EXCEPT ![a] = IF \E m \in DOMAIN hdir : m.k = "t" /\ m # n THEN "clean" ELSE "inspect"]
       ELSE /\ pc' = [pc EXCEPT ![a] = "inspect"]
            /\ UNCHANGED <<hdir, hpend>>
    /\ UNCHANGED <<Locals, lock, cur, prev, hf, hfd, hdirD, srv, Counts>>
    /\ UNCHANGED Marks

StagePc(st) ==
    CASE st = "switching"    -> "switch"
      [] st = "draining"     -> "drain"
      [] st = "starting"     -> "start"
      [] st = "rolling-back" -> "rollback"

\* Inspect `handover/state`, `builds/active`, and the running server.
\* If an unfinished `handover/state` is on disk, resume it first (unless `overwrite_prev` skips it on "to").
Inspect(a) ==
    /\ pc[a] = "inspect"
    /\ IF HasState /\ ~(Bug = "overwrite_prev" /\ IsTo(verb[a]))
       THEN IF StateRec.kind # "rec"
            THEN /\ pc' = [pc EXCEPT ![a] = "unlock"]
                 /\ UNCHANGED <<rtgt, rprev, didOwn>>
            ELSE /\ rtgt' = [rtgt EXCEPT ![a] = StateRec.target]
                 /\ rprev' = [rprev EXCEPT ![a] = StateRec.prev]
                 /\ didOwn' = [didOwn EXCEPT ![a] = (verb[a] = "resume" \/ tgt[a] = StateRec.target)]
                 /\ pc' = [pc EXCEPT ![a] = StagePc(StateRec.stage)]
       ELSE IF verb[a] = "resume"
       THEN IF srv.b = cur /\ ~srv.draining
            THEN /\ pc' = [pc EXCEPT ![a] = "unlock"]
                 /\ didOwn' = [didOwn EXCEPT ![a] = TRUE]
                 /\ UNCHANGED <<rtgt, rprev>>
            ELSE /\ rtgt' = [rtgt EXCEPT ![a] = cur]
                 /\ rprev' = [rprev EXCEPT ![a] = 0]
                 /\ didOwn' = [didOwn EXCEPT ![a] = TRUE]
                 /\ pc' = [pc EXCEPT ![a] = IF srv.b # 0 THEN "wdrain" ELSE "wstart"]
       ELSE \* IsTo(verb[a])
            LET want == tgt[a]
                valid == want \in Builds /\ (want \in Tested \/ Bug = "allow_untested")
                already == (cur = want /\ srv.b = want /\ ~srv.draining)
                prevChoice == IF cur # want THEN cur ELSE 0
                \* The supervisor that will start the target (the launch agent's) cannot read it: refused before
                \* anything changes (the studio, 2026-11-30: an older supervisor found the target damaged and halted).
                unread == Agent /\ want \notin SupReads /\ Bug # "starter_unread"
            IN IF ~valid \/ already \/ unread
               THEN /\ pc' = [pc EXCEPT ![a] = "unlock"]
                    /\ didOwn' = [didOwn EXCEPT ![a] = TRUE]
                    /\ UNCHANGED <<rtgt, rprev>>
               ELSE /\ rtgt' = [rtgt EXCEPT ![a] = want]
                    /\ rprev' = [rprev EXCEPT ![a] = prevChoice]
                    /\ didOwn' = [didOwn EXCEPT ![a] = TRUE]
                    /\ pc' = [pc EXCEPT ![a] = "wswitch"]
    \* A fresh `handover <t>` of a build that swaps the checks clears supervise/stopped (noteHandoverBegin).
    /\ stopMark' = IF IsTo(verb[a]) /\ ~(HasState /\ ~(Bug = "overwrite_prev" /\ IsTo(verb[a])))
                      /\ tgt[a] \in Builds /\ (tgt[a] \in Tested \/ Bug = "allow_untested")
                      /\ ~(Agent /\ tgt[a] \notin SupReads /\ Bug # "starter_unread")
                      /\ Bug # "in_memory_only"
                   THEN "none" ELSE stopMark
    /\ UNCHANGED <<verb, tgt, wf, lock, cur, prev, HDisk, srv, Counts, stops, asPerson, orphan>>

\* Write `.state-*` (synced unless `no_sync`) and rename it over `handover/state`; `in_memory_only` writes nothing.
\* Old inodes remain intact until `SyncH` commits the directory, matching POSIX rename semantics.
WriteState(a, fromPc, st, syncPc, nextPc) ==
    /\ pc[a] = fromPc
    /\ IF Bug = "in_memory_only"
       THEN /\ pc' = [pc EXCEPT ![a] = nextPc]
            /\ UNCHANGED <<wf, HDisk>>
       ELSE /\ FreeFids # {}
            /\ LET f == PickFreeFid
                   rec == [kind |-> "rec", target |-> rtgt[a], prev |-> rprev[a], stage |-> st]
               IN /\ hf' = [hf EXCEPT ![f] = rec]
                  /\ hfd' = IF Bug = "no_sync" THEN hfd ELSE [hfd EXCEPT ![f] = rec]
                  /\ hdir' = Add(hdir, SName, f)
                  /\ hpend' = Append(hpend, Op(NoName, SName, f))
                  /\ wf' = [wf EXCEPT ![a] = f]
                  /\ pc' = [pc EXCEPT ![a] = IF Bug = "no_sync" THEN nextPc ELSE syncPc]
                  /\ UNCHANGED hdirD
    /\ UNCHANGED <<verb, tgt, rtgt, rprev, didOwn, lock, cur, prev, srv, Counts>>
    /\ UNCHANGED Marks

SyncState(a, fromPc, nextPc) ==
    /\ pc[a] = fromPc
    /\ SyncH
    /\ pc' = [pc EXCEPT ![a] = nextPc]
    /\ UNCHANGED <<Locals, lock, cur, prev, hdir, srv, Counts>>
    /\ UNCHANGED Marks

\* Switch `builds/active` to `rtgt[a]` (idempotent when `cur = rtgt[a]`, matching `Builds::makeCurrent`).
Switch(a) ==
    /\ pc[a] = "switch"
    /\ IF cur # rtgt[a]
       THEN /\ prev' = cur
            /\ cur' = rtgt[a]
       ELSE UNCHANGED <<cur, prev>>
    /\ pc' = [pc EXCEPT ![a] = "wdrain"]
    /\ UNCHANGED <<Locals, lock, HDisk, srv, Counts>>
    /\ UNCHANGED Marks

\* A handover's stop of a running server (legacy, `--interrupt`, or a rollback replacing a build) is `handover-stop`:
\* the server exits 75 and supervise/stopped is left as it was. `stop_marks` (the code before 2026-11-29, the studio's
\* 2026-11-29 outage) sent plain `stop`, which writes the marker, and the agent's supervisor then started nothing.
HandoverStopMark ==
    stopMark' = IF Bug = "stop_marks" /\ srv.b # 0 /\ srv'.b = 0 THEN "handover" ELSE stopMark

\* Replace any running server not already serving `rtgt[a]`. One that can be swapped to it (Swappable) is asked to swap:
\* it execs the target in place with its drivers (SrvSwap), and nothing it runs ends. Any other is drained (or, for
\* LegacyBuild, stopped): asked to drain (a new request starts a new deadline). Then wait in "drain_wait". A swap
\* already asked (by a command that died) is waited for as it is.
\* A swap asked of a server already draining (a supervisor's drain) sets the drain aside (draining FALSE), as the
\* server does (server.cpp, `swap <hash>`; Drain::setAside). Until 2026-11-30 the code kept draining, and a usage refresh
\* a draining server never finishes kept its swap point away (the studio: a rollback's swap back that never came).
DrainStep(a) ==
    /\ pc[a] = "drain"
    /\ IF srv.b = 0
       THEN /\ pc' = [pc EXCEPT ![a] = "wstart"]
            /\ UNCHANGED srv
       ELSE IF srv.to # 0
       THEN /\ pc' = [pc EXCEPT ![a] = "drain_wait"]
            /\ UNCHANGED srv
       ELSE IF srv.b = rtgt[a] /\ ~srv.draining
       THEN /\ pc' = [pc EXCEPT ![a] = "clear"]
            /\ UNCHANGED srv
       ELSE IF Swappable(srv, rtgt[a]) /\ (verb[a] # "to!" \/ Bug = "interrupt_swaps")
       THEN /\ srv' = [srv EXCEPT !.to = rtgt[a], !.draining = (Bug = "swap_keeps_drain" /\ srv.draining), !.late = FALSE]
            /\ pc' = [pc EXCEPT ![a] = "drain_wait"]
       ELSE IF srv.b = LegacyBuild \/ Bug = "stop_cuts"
       THEN /\ srv' = DownSrv
            /\ pc' = [pc EXCEPT ![a] = "wstart"]
       ELSE /\ srv' = IF srv.draining THEN srv ELSE [srv EXCEPT !.draining = TRUE, !.late = FALSE]
            /\ pc' = [pc EXCEPT ![a] = "drain_wait"]
    /\ HandoverStopMark
    /\ UNCHANGED <<Locals, lock, cur, prev, HDisk, Counts, stops, asPerson, orphan>>

\* Wait for the server: a swap asked is carried out or refused (SrvSwap); a draining server exits at a quiet point
\* (then start), or a server of `rtgt[a]` serves (done: a swap carried out, or a drain's restart), or the drain was
\* withdrawn because work outlasted the deadline. Withdrawn, or the swap refused, the handover is deferred:
\* `builds/active` goes back to `rprev[a]` when that is the build still serving (nothing is stopped), and otherwise is
\* left as it is. Only "to!" (--interrupt) stops the server then; `defer_stops` stops it for any handover.
DrainWait(a) ==
    /\ pc[a] = "drain_wait"
    /\ IF srv.b = 0
       THEN /\ pc' = [pc EXCEPT ![a] = "wstart"]
            /\ UNCHANGED srv
       ELSE IF srv.to # 0
       THEN UNCHANGED <<pc, srv>>
       ELSE IF srv.b = rtgt[a] /\ ~srv.draining
       THEN /\ pc' = [pc EXCEPT ![a] = "clear"]
            /\ UNCHANGED srv
       ELSE IF srv.draining
       THEN IF verb[a] = "to!"
            THEN \* `--interrupt` stops a server still draining once its grace (interrupt_grace_ms) has passed.
                 \/ UNCHANGED <<pc, srv>>
                 \/ /\ srv' = DownSrv
                    /\ pc' = [pc EXCEPT ![a] = "wstart"]
            ELSE UNCHANGED <<pc, srv>>
       ELSE IF verb[a] = "to!" \/ Bug = "defer_stops"
       THEN /\ srv' = DownSrv
            /\ pc' = [pc EXCEPT ![a] = "wstart"]
       ELSE /\ pc' = [pc EXCEPT ![a] = IF rprev[a] # 0 /\ srv.b = rprev[a] THEN "wrollback" ELSE "clear"]
            /\ UNCHANGED srv
    /\ HandoverStopMark
    /\ UNCHANGED <<Locals, lock, cur, prev, HDisk, Counts, stops, asPerson, orphan>>

\* `held_is_gap` (the code before 2026-12-04; the studio's install): a server whose loop is held answers no probe
\* while it still holds its socket. The handover timed that silence as the swap's exec (its socket away) and gave up
\* after start_wait_ms, ending the command failed while the swap it had asked was still to come; the server took the
\* swap, swapped at its swap point and served the target. The code tells a held loop (connected, no answer) from an
\* exec (no socket) and waits for a held one under the drain's deadline (handover.cpp Drain, ServerSeen::held), so
\* with `Bug = "none"` this step is never enabled: DrainWait waits for the swap's outcome (SrvSwap).
HeldTakenForGap(a) ==
    /\ Bug = "held_is_gap"
    /\ pc[a] = "drain_wait" /\ srv.b # 0 /\ srv.to # 0
    /\ pc' = [pc EXCEPT ![a] = "unlock"]
    /\ failed' = [failed EXCEPT ![a] = didOwn[a]]
    /\ UNCHANGED <<Locals, lock, cur, prev, HDisk, srv, Tallies>>
    /\ UNCHANGED Marks

\* Start `rtgt[a]` (through `current/bin/nexus-server serve`) and wait for it to answer SERVING.
\* Where the launch agent runs the server, a command other than its supervisor starts it with `launchctl kickstart`
\* (Forks is FALSE): its supervisor resumes `handover/state` once the lock is free, so the command hands the lock over
\* and awaits the outcome. `hold_lock_start` keeps the lock while it waits: no server can come, and the start times out.
Forks(a) == ~Agent \/ a = Sup

\* Each start step clears supervise/stopped (noteHandoverStart): a start is an explicit start, so the supervisor it is
\* handed to starts it. `stop_marks` leaves the marker.
StartClearsStop == stopMark' = IF Bug = "stop_marks" THEN stopMark ELSE "none"

\* The command's outcome: a start that failed or timed out fails its own handover (didOwn), not one it resumed first.
StartFails(a, fails) == failed' = [failed EXCEPT ![a] = fails /\ didOwn[a]]

StartStep(a) ==
    /\ pc[a] = "start"
    /\ IF srv.b = rtgt[a] /\ ~srv.draining
       THEN /\ pc' = [pc EXCEPT ![a] = "clear"]
            /\ UNCHANGED <<srv, lock, failed>>
       ELSE IF srv.b # 0
       THEN /\ pc' = [pc EXCEPT ![a] = "wdrain"]
            /\ UNCHANGED <<srv, lock, failed>>
       ELSE IF ~Forks(a) /\ Bug # "hold_lock_start"
       THEN /\ lock' = IF lock = a THEN None ELSE lock
            /\ pc' = [pc EXCEPT ![a] = "await"]
            /\ UNCHANGED <<srv, failed>>
       ELSE IF Forks(a) /\ (rtgt[a] \notin Broken \/ Bug = "serve_broken")
       THEN /\ srv' = UpSrv(rtgt[a])
            /\ UNCHANGED <<pc, lock, failed>>
       ELSE /\ UNCHANGED <<srv, lock>>
            /\ StartFails(a, Bug = "no_rollback" \/ rprev[a] = 0)
            /\ pc' = [pc EXCEPT ![a] = IF Bug = "no_rollback" \/ rprev[a] = 0 THEN "clear" ELSE "wrollback"]
    /\ StartClearsStop
    /\ UNCHANGED <<Locals, cur, prev, HDisk, Tallies, stops, asPerson, orphan>>

\* Switch `builds/active` back to `rprev[a]` (idempotent via `Builds::makeCurrent(rprev[a])`).
RollbackSwitch(a) ==
    /\ pc[a] = "rollback"
    /\ srv' = IF srv.b # 0 /\ srv.b # rprev[a] THEN DownSrv ELSE srv
    /\ IF cur # rprev[a]
       THEN /\ prev' = cur
            /\ cur' = rprev[a]
       ELSE UNCHANGED <<cur, prev>>
    /\ pc' = [pc EXCEPT ![a] = "start_rb"]
    /\ HandoverStopMark
    /\ UNCHANGED <<Locals, lock, HDisk, Counts, stops, asPerson, orphan>>

\* Start `rprev[a]` and wait for it to answer SERVING.
StartRollback(a) ==
    /\ pc[a] = "start_rb"
    /\ IF srv.b = rprev[a] /\ ~srv.draining
       THEN /\ pc' = [pc EXCEPT ![a] = "clear"]
            /\ UNCHANGED <<srv, lock, failed>>
       ELSE IF srv.b = 0 /\ ~Forks(a) /\ Bug # "hold_lock_start"
       THEN /\ lock' = IF lock = a THEN None ELSE lock
            /\ pc' = [pc EXCEPT ![a] = "await"]
            /\ UNCHANGED <<srv, failed>>
       ELSE IF srv.b = 0 /\ Forks(a) /\ rprev[a] \notin Broken
       THEN /\ srv' = UpSrv(rprev[a])
            /\ UNCHANGED <<pc, lock, failed>>
       ELSE /\ pc' = [pc EXCEPT ![a] = "unlock"]
            /\ failed' = [failed EXCEPT ![a] = TRUE]
            /\ UNCHANGED <<srv, lock>>
    /\ StartClearsStop
    /\ UNCHANGED <<Locals, cur, prev, HDisk, Tallies, stops, asPerson, orphan>>

\* A command that handed the start to the launch agent waits, without the lock, until no `handover/state` is left (the
\* supervisor finished it, rolled back or not, or a later handover did). Its own handover done, it reports what serves;
\* resuming another's interrupted handover first, it takes the lock again and goes on with its own.
Await(a) ==
    /\ pc[a] = "await"
    /\ IF ~HasState
       THEN IF didOwn[a]
            THEN /\ pc' = [pc EXCEPT ![a] = "idle"]
                 \* A handover a later one has superseded (`cur` moved past its target and previous: only a handover
                 \* moves it so) did finish; what serves is the later one's doing. "await_superseded_fails" (the code
                 \* before 2026-11-30) reports it failed.
                 /\ StartFails(a, ~(srv.b \in {rtgt[a], rprev[a]} \ {0} /\ ~srv.draining)
                                  /\ (cur \in {rtgt[a], rprev[a]} \/ Bug = "await_superseded_fails"))
                 /\ ResetLocals(a)
            ELSE /\ pc' = [pc EXCEPT ![a] = "lock"]
                 /\ UNCHANGED <<Locals, failed>>
       ELSE UNCHANGED <<pc, Locals, failed>>
    /\ UNCHANGED <<lock, cur, prev, HDisk, srv, Tallies>>
    /\ UNCHANGED Marks

\* The launch agent's supervisor polls: with the handover lock free and `handover/state` left, or no server running,
\* it runs the steps of `handover resume` (Start does not count it in `ops`: it runs as often as it is needed).
\* What the supervisor wants to run: an unfinished `handover/state` whatever supervise/stopped says, or, with no
\* server running, `current` unless the person stopped it (supervise_state.h stopHolds). `stop_marks` puts back the
\* supervisor before 2026-11-29, for which the marker held over everything (it exited `stopped`).
\* One that cannot read `current` (SupReads) halts on it: it wants nothing.
SupWants ==
    /\ cur \in SupReads
    /\ IF Bug = "stop_marks"
       THEN stopMark = "none" /\ (HasState \/ srv.b = 0)
       ELSE HasState \/ (srv.b = 0 /\ stopMark = "none")

SupStart ==
    /\ Agent
    /\ pc[Sup] = "idle" /\ lock = None
    /\ SupWants
    /\ pc' = [pc EXCEPT ![Sup] = "lock"]
    /\ ResetLocals(Sup)
    /\ failed' = [failed EXCEPT ![Sup] = FALSE]
    \* Resuming an unfinished handover, it clears the marker the earlier stop left (yieldStopToHandover).
    /\ stopMark' = IF HasState /\ Bug # "stop_marks" THEN "none" ELSE stopMark
    /\ UNCHANGED <<lock, cur, prev, HDisk, srv, Tallies, stops, asPerson, orphan>>

\* A command awaiting the supervisor gives up after agent_wait_ms (handover.cpp Await): only once the supervisor will
\* not take `handover/state` (it exited, as with `stop_marks`). The record stays for a later resume.
AwaitGiveUp(a) ==
    /\ pc[a] = "await" /\ HasState
    /\ Agent /\ pc[Sup] = "idle" /\ ~SupWants
    /\ pc' = [pc EXCEPT ![a] = "idle"]
    /\ failed' = [failed EXCEPT ![a] = didOwn[a]]
    /\ ResetLocals(a)
    /\ UNCHANGED <<lock, cur, prev, HDisk, srv, Tallies, Marks>>

\* Remove `handover/state`, then sync `handover/`.
ClearState(a) ==
    /\ pc[a] = "clear"
    /\ IF HasState
       THEN ChangeH(Op(SName, NoName, 0))
       ELSE UNCHANGED <<hdir, hpend>>
    /\ pc' = [pc EXCEPT ![a] = IF Bug = "no_sync" THEN (IF didOwn[a] THEN "unlock" ELSE "inspect") ELSE "sclear"]
    /\ UNCHANGED <<Locals, lock, cur, prev, hf, hfd, hdirD, srv, Counts>>
    /\ UNCHANGED Marks

SyncClear(a) ==
    /\ pc[a] = "sclear"
    /\ SyncH
    /\ pc' = [pc EXCEPT ![a] = IF didOwn[a] THEN "unlock" ELSE "inspect"]
    /\ UNCHANGED <<Locals, lock, cur, prev, hdir, srv, Counts>>
    /\ UNCHANGED Marks

Unlock(a) ==
    /\ pc[a] = "unlock"
    /\ lock' = IF lock = a THEN None ELSE lock
    /\ pc' = [pc EXCEPT ![a] = "idle"]
    /\ ResetLocals(a)
    /\ UNCHANGED <<cur, prev, HDisk, srv, Counts>>
    /\ UNCHANGED Marks

\* Server and environment actions.
TurnOpen ==
    /\ srv.b # 0 /\ ~srv.turn /\ turns < MaxTurns
    /\ srv' = [srv EXCEPT !.turn = TRUE, !.sent = 1]
    /\ turns' = turns + 1
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, failed, ops, crashes, deaths>>
    /\ UNCHANGED Marks

TurnEnd ==
    /\ srv.turn
    /\ srv' = [srv EXCEPT !.turn = FALSE, !.sent = 0]
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, Counts>>
    /\ UNCHANGED Marks

\* A background agent starts in some session, or the last one running ends (the driver's child-agents count).
AgentsStart ==
    /\ srv.b # 0 /\ ~srv.agents /\ turns < MaxTurns
    /\ srv' = [srv EXCEPT !.agents = TRUE]
    /\ turns' = turns + 1
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, failed, ops, crashes, deaths>>
    /\ UNCHANGED Marks

AgentsEnd ==
    /\ srv.agents
    /\ srv' = [srv EXCEPT !.agents = FALSE]
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, Counts>>
    /\ UNCHANGED Marks

DrainLate ==
    /\ srv.b # 0 /\ srv.draining /\ ~srv.late
    /\ Bug # "no_drain_deadline"
    /\ srv' = [srv EXCEPT !.late = TRUE]
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, Counts>>
    /\ UNCHANGED Marks

SrvDrainExit ==
    /\ srv.b # 0 /\ srv.draining /\ ExitReady(srv)
    /\ srv' = DownSrv
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, Counts>>
    /\ UNCHANGED Marks

\* Work still running at the drain's deadline: the server stops draining and serves on (late stays: its drain was
\* withdrawn). The next `drain` asked starts a new deadline.
Withdraw ==
    /\ srv.b # 0 /\ srv.draining /\ srv.late /\ ~ExitReady(srv)
    /\ srv' = [srv EXCEPT !.draining = FALSE]
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, Counts>>
    /\ UNCHANGED Marks

\* A server asked to swap (srv.to) does so at the end of a round of its loop (server/swap.h swapVerdict): it writes the
\* swap record (its drivers' and services' processes, pipes, unwritten bytes and the supervisors' state) and execs the
\* target's binary in place, keeping the store lock, its children and its login session. Then one of:
\*   - the target adopts it all and serves (`to` takes a swap and works): every turn and background agent goes on as it
\*     was, nothing is written to a driver again, and nothing is shown in a conversation (the drivers are not started
\*     again, so no harness re-applies a model). `swap_drops` puts back a target that ends the drivers it is handed;
\*     `swap_resends` one that writes the open turn's prompt again (as a resume of an interrupted turn would);
\*     `swap_as_person` one that re-applies each session's settings, which a harness shows as the person's /model;
\*     `swap_present_first` one whose start tells a session present before it adopts (Drivers::present ahead of
\*     Drivers::adopt, as the start does for the primary conversation): a supervisor made then cuts the open turn
\*     and starts a second driver, which the adoption drops and leaves running.
\*   - `swap_to_older`: the target does not take a swap. It starts as a fresh server: the drivers it was handed run on
\*     with no server holding them, and it starts new ones for their sessions.
\*   - the swap is refused: no swap point came, the exec failed, or the target refused the record and exec'd back. The
\*     old build serves on with its work and drains instead, as a server that cannot swap would: it exits at a quiet
\*     point, or withdraws and the handover is deferred (DrainWait). The store's lock goes back with the rest: the
\*     target never closes the descriptor it was handed, even when it cannot replay the store (Fs::adopt_lock).
\*     `swap_refused_ends` puts back a target that closed it: the build gone back to cannot take the record, and
\*     ends with every driver.
\*   - the target crashes once exec'd (`to \in Broken`): the process ends and its drivers with it, as in a crash.
SrvSwap ==
    /\ srv.b # 0 /\ srv.to # 0
    /\ LET t == srv.to
           kept == Bug # "swap_drops"
       IN \/ /\ t \notin Broken /\ t \in Swaps /\ ~srv.draining
             /\ srv' = [b |-> t, draining |-> FALSE, late |-> FALSE, to |-> 0,
                        turn |-> srv.turn /\ kept /\ Bug # "swap_present_first", agents |-> srv.agents /\ kept,
                        sent |-> IF ~kept THEN 0
                                 ELSE IF Bug = "swap_resends" /\ srv.turn THEN srv.sent + 1 ELSE srv.sent]
             /\ asPerson' = (asPerson \/ Bug = "swap_as_person")
             /\ orphan' = (orphan \/ (Bug = "swap_present_first" /\ srv.turn))
          \/ /\ t \notin Broken /\ t \notin Swaps
             /\ srv' = UpSrv(t)
             /\ orphan' = TRUE
             /\ UNCHANGED asPerson
          \/ /\ srv' = IF Bug = "swap_refused_ends" THEN DownSrv
                       ELSE [srv EXCEPT !.to = 0, !.draining = TRUE, !.late = FALSE]
             /\ UNCHANGED <<asPerson, orphan>>
          \/ /\ t \in Broken
             /\ srv' = DownSrv
             /\ UNCHANGED <<asPerson, orphan>>
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, Counts, stopMark, stops>>

\* The person's `nexus-server stop`: the server writes supervise/stopped, then ends; the supervisor honours it
\* (SupWants) until a handover or `supervise --start` starts a build again.
PersonStop ==
    /\ stops < MaxStops /\ srv.b # 0
    /\ srv' = DownSrv
    /\ stopMark' = "person"
    /\ stops' = stops + 1
    /\ UNCHANGED <<pc, Locals, lock, cur, prev, HDisk, Counts, asPerson, orphan>>

\* Actor killed (SIGKILL): disk stays as it is, OS lock released at once.
Die(a) ==
    /\ pc[a] # "idle" /\ deaths < MaxDeaths
    /\ pc' = [pc EXCEPT ![a] = "idle"]
    /\ lock' = IF lock = a THEN None ELSE lock
    /\ deaths' = deaths + 1
    /\ ResetLocals(a)
    /\ UNCHANGED <<cur, prev, HDisk, srv, failed, ops, crashes, turns>>
    /\ UNCHANGED Marks

\* Machine crash: all processes end (locks released, server down); unsynced file bytes revert or stay, and any ordered
\* subset of unsynced handover/ directory ops survives.
Crash ==
    /\ crashes < MaxCrashes
    /\ \E keep \in SUBSET (1..Len(hpend)), keepF \in SUBSET {f \in Fids : hf[f] # hfd[f]} :
        LET d == Replay(hdirD, Pick(hpend, keep, 1))
            live == {d[n] : n \in DOMAIN d}
            f == [x \in Fids |-> IF x \notin live THEN FreeFile
                                 ELSE IF x \in keepF THEN hf[x] ELSE hfd[x]]
        IN /\ hdir' = d /\ hdirD' = d
           /\ hpend' = <<>>
           /\ hf' = f /\ hfd' = f
    /\ pc' = [a \in Procs |-> "idle"]
    /\ lock' = None
    /\ srv' = DownSrv
    /\ crashes' = crashes + 1
    /\ ResetAll
    /\ UNCHANGED <<cur, prev, failed, ops, deaths, turns>>
    /\ UNCHANGED Marks

Step(a) ==
    \/ LockTry(a) \/ LockGiveUp(a) \/ Settle(a) \/ CleanOne(a) \/ Inspect(a)
    \/ WriteState(a, "wswitch", "switching", "sswitch", "switch")
    \/ SyncState(a, "sswitch", "switch")
    \/ Switch(a)
    \/ WriteState(a, "wdrain", "draining", "sdrain", "drain")
    \/ SyncState(a, "sdrain", "drain")
    \/ DrainStep(a) \/ DrainWait(a) \/ HeldTakenForGap(a)
    \/ WriteState(a, "wstart", "starting", "sstart", "start")
    \/ SyncState(a, "sstart", "start")
    \/ StartStep(a)
    \/ WriteState(a, "wrollback", "rolling-back", "srollback", "rollback")
    \/ SyncState(a, "srollback", "rollback")
    \/ RollbackSwitch(a) \/ StartRollback(a)
    \/ ClearState(a) \/ SyncClear(a) \/ Unlock(a)
    \/ Await(a) \/ AwaitGiveUp(a)

Done ==
    /\ \A a \in Actors : pc[a] = "idle" /\ ops[a] = MaxOps
    /\ \A a \in Procs : pc[a] = "idle"
    /\ ~srv.draining /\ srv.to = 0
    /\ UNCHANGED vars

Next ==
    \/ \E a \in Actors : \E v \in Verbs, t \in Builds \cup {0} : Start(a, v, t)
    \/ \E a \in Procs : Step(a) \/ Die(a)
    \/ SupStart
    \/ PersonStop
    \/ TurnOpen \/ TurnEnd \/ AgentsStart \/ AgentsEnd \/ DrainLate \/ SrvDrainExit \/ Withdraw \/ SrvSwap
    \/ Crash
    \/ Done

Spec == Init /\ [][Next]_vars

\* Fairness: an actor that has begun a command takes its steps; a draining server's deadline eventually passes and a
\* ready draining server exits, or one still holding work withdraws. TurnEnd, AgentsEnd, Start, Die, and Crash are
\* never assumed.
Live ==
    /\ Spec
    /\ (\A a \in Procs : WF_vars(Step(a)))
    /\ WF_vars(SupStart)
    /\ WF_vars(DrainLate)
    /\ WF_vars(SrvDrainExit)
    /\ WF_vars(Withdraw)
    /\ WF_vars(SrvSwap)

\* Cut-and-resume spec: actor "a1" starts one handover (to any build, good or broken) and may be killed or crashed at
\* any step; actor "a2" runs `handover resume` after "a1" has ended and finishes unhindered.
A1Start == \E t \in Builds, v \in {"to", "to!"} : ops["a1"] = 0 /\ Start("a1", v, t)
ResumeTrigger == ops["a1"] = 1 /\ pc["a1"] = "idle" /\ ops["a2"] = 0 /\ Start("a2", "resume", 0)

CutResumeNext ==
    \/ A1Start
    \/ Step("a1") \/ Die("a1")
    \/ ResumeTrigger
    \/ Step("a2")
    \/ (Agent /\ (Step(Sup) \/ SupStart))
    \/ TurnOpen \/ TurnEnd \/ AgentsStart \/ AgentsEnd \/ DrainLate \/ SrvDrainExit \/ Withdraw \/ SrvSwap
    \/ (ops["a2"] = 0 /\ Crash)
    \/ Done

CutResumeLive ==
    /\ Init
    /\ [][CutResumeNext]_vars
    /\ WF_vars(A1Start)
    /\ WF_vars(Step("a1"))
    /\ WF_vars(Step("a2"))
    /\ WF_vars(DrainLate)
    /\ WF_vars(SrvDrainExit)
    /\ WF_vars(Withdraw)
    /\ WF_vars(SrvSwap)
    /\ WF_vars(ResumeTrigger)
    /\ WF_vars(Agent /\ Step(Sup))
    /\ WF_vars(SupStart)

-----------------------------------------------------------------------------
\* Properties

AllPcs == {"idle", "lock", "settle", "clean", "inspect",
           "wswitch", "sswitch", "switch",
           "wdrain", "sdrain", "drain", "drain_wait",
           "wstart", "sstart", "start",
           "wrollback", "srollback", "rollback", "start_rb",
           "clear", "sclear", "unlock", "await"}

TypeOK ==
    /\ pc \in [Procs -> AllPcs]
    /\ failed \in [Procs -> BOOLEAN]
    /\ lock \in Procs \cup {None}
    /\ cur \in Builds
    /\ prev \in Builds \cup {0}
    /\ srv.b \in Builds \cup {0, LegacyBuild}
    /\ srv.draining \in BOOLEAN /\ srv.turn \in BOOLEAN /\ srv.agents \in BOOLEAN /\ srv.late \in BOOLEAN
    /\ srv.to \in Builds \cup {0} /\ srv.sent \in 0..2
    /\ stopMark \in {"none", "person", "handover"}
    /\ asPerson \in BOOLEAN /\ orphan \in BOOLEAN

\* At most one handover runs past the lock at a time, and its holder owns every step. A command awaiting the launch
\* agent's supervisor holds no lock and takes no step on disk or on the server.
Running == {"idle", "lock", "await"}
OneHandover ==
    /\ Cardinality({a \in Procs : pc[a] \notin Running}) <= 1
    /\ \A a \in Procs : pc[a] \notin Running => lock = a

\* `current` always names a tested build.
CurrentTested == cur \in Tested

\* A broken build never reaches SERVING.
NeverServesBroken == srv.b \notin Broken

\* Every durable `handover/state` record on disk is whole, names a tested target, and keeps a working rollback build.
StateValid ==
    HasState =>
        /\ StateRec.kind = "rec"
        /\ StateRec.target \in Tested
        /\ StateRec.prev \in (Tested \ Broken) \cup {0}
        /\ StateRec.stage \in Stages

\* Whenever no handover is running and no unfinished `handover/state` is on disk, `current` is a working build.
IdleCurrentWorks ==
    (~HasState /\ \A a \in Procs : pc[a] = "idle") => cur \in (Tested \ Broken)

\* A non-legacy server with an open turn never stops for a handover before its drain deadline, except by the operator's
\* `--interrupt` (which stops once its short grace passes, not at the deadline), the person's own stop, a crash, or a
\* crash of the build it was swapped to (SwapCrashed).
SwapCrashed == srv.to \in Broken
DrainCutsOnlyLate ==
    [][(srv.b # 0 /\ srv.b # LegacyBuild /\ srv'.b = 0 /\ srv.turn /\ crashes' = crashes /\ stops' = stops)
         => srv.late \/ SwapCrashed \/ \E a \in Actors : verb[a] = "to!" /\ pc[a] = "drain_wait"]_vars

\* A running server that was not asked to drain stops only when it is a pre-drain legacy server, or one whose drain was
\* withdrawn (late) that the operator's --interrupt stops (or the machine crashes, or the build it was swapped to does).
StopOnlyLegacy ==
    [][(srv.b # 0 /\ ~srv.draining /\ srv'.b = 0 /\ crashes' = crashes /\ stops' = stops)
         => srv.b = LegacyBuild \/ srv.late \/ SwapCrashed]_vars

\* An upgrade never interrupts a working AI: a server that knows `drain` and holds work (an open turn, a driver starting
\* one, or a background agent) is never stopped by a handover, except by the operator's explicit --interrupt (or the
\* machine crashes, or the build it was swapped to crashes once exec'd, as a crash does). docs/roadmap.sexp,
\* t-takeover-no-interrupt.
NeverCutsWork ==
    [][(srv.b # 0 /\ srv.b # LegacyBuild /\ Work(srv) /\ srv'.b = 0 /\ crashes' = crashes /\ stops' = stops)
         => SwapCrashed \/ \E a \in Actors : verb[a] = "to!" /\ pc[a] = "drain_wait"]_vars

\* The swap replaces the build in place and the work goes on: whenever the serving build changes with no stop between
\* (only a swap does that), every open turn and background agent is still there, as it was. docs/roadmap.sexp,
\* t-takeover-no-interrupt: "the driver outlives the old server and the new one reattaches it".
SwapKeepsWork ==
    [][(srv.b # 0 /\ srv'.b # 0 /\ srv'.b # srv.b) => (srv'.turn = srv.turn /\ srv'.agents = srv.agents)]_vars

\* Reachability, never a property of the design: the target adopts an open turn (SrvSwap's adopt branch). Checked only
\* where it must be violated (witnesses/HSwapAdoptsWork.cfg), so a passing swap config is known to reach a swap that
\* works and SwapKeepsWork is not vacuous.
SwapNeverAdoptsWork ==
    [][~(srv.b # 0 /\ srv.to # 0 /\ srv.turn /\ srv'.b = srv.to /\ srv'.to = 0 /\ srv'.turn)]_vars

\* A swap is never asked of a draining server: asking it sets the drain aside (server.cpp `swap <hash>`, Drain::setAside).
\* A draining server skips the work a swap point waits on (a usage refresh it never finishes), so a swap asked while it
\* drains never comes: on the studio, 2026-11-30, a rollback's swap back waited until the supervisor killed the server.
SwapNotDraining == srv.to # 0 => ~srv.draining

\* A command never ends failed while a swap is still to come: what it waits for may yet serve its target (the studio,
\* 2026-12-04: install failed, then the server swapped and served the target). Reversed witness HHeldIsGap.
NoFailMidSwap == [][\A a \in Procs : (~failed[a] /\ failed'[a]) => srv'.to = 0]_vars

\* `handover <build> --interrupt` never asks a swap: the operator's override drains, stops the work once its grace has
\* passed, and starts the target fresh under the supervisor, so nothing rests on the running build reading the target.
\* (2026-11-30: an --interrupt handover asked a swap; the old build could not read the target's manifest and refused.)
InterruptNeverSwaps ==
    [][\A a \in Actors : (pc[a] = "drain" /\ verb[a] = "to!") => ~(srv.to = 0 /\ srv'.to # 0)]_vars

\* No prompt reaches a driver twice: the open turn's prompt is written once, across any swap (a resume would write it,
\* or a "please continue", again).
PromptOnce == srv.sent <= 1

\* Nothing the handover does is shown in a conversation as the person's act, such as a model switch.
NothingAsPerson == ~asPerson

\* Every driver running is held by the server: none is left running unowned beside a new one for its session.
NoOrphanDriver == ~orphan

\* Every handover or resume begun finishes (done, rolled back, refused, or busy).
HandoverEnds == \A a \in Procs : (pc[a] # "idle") ~> (pc[a] = "idle")

\* A handover that reaches `starting` (a working target, or a broken one with a previous build to roll back to) ends
\* with its target or its previous build serving: the start the launch agent makes is never blocked by the command
\* waiting on it (2026-11-28, the studio: `did not answer SERVING within 30000 ms ... rollback ... failed`). A command
\* killed or cut by a crash ends without failing; `handover resume` or the supervisor then finishes it
\* (AlwaysRecoversToServing). A person's `nexus-server stop` (PersonStop) of the build that served is theirs, not a
\* failed start: the command then reports nothing serving, and the property holds by `stopMark = "person"`.
StartServes ==
    \A a \in Actors : (pc[a] = "start" /\ (rtgt[a] \notin Broken \/ rprev[a] # 0))
                        ~> (pc[a] = "idle" /\ (~failed[a] \/ stopMark = "person"))

\* After any handover outcome (every command idle), some build is serving or the launch agent's supervisor is restarting
\* one: it is running, or what it polls for holds (SupWants). The one exception is the person's own `nexus-server stop`
\* with no handover unfinished. The studio, 2026-11-29: `handover --interrupt`'s `stop` wrote supervise/stopped, the
\* supervisor exited `stopped`, and nothing served (witnesses/HInterruptMarksStopped).
ServingOrRestarting ==
    (Agent /\ \A a \in Actors : pc[a] = "idle")
        => \/ srv.b # 0
           \/ pc[Sup] # "idle"
           \/ SupWants
           \/ (stopMark = "person" /\ ~HasState)

\* Cut anywhere (SIGKILL or power loss, target working or broken, turn open or not), `handover resume` brings a
\* working tested build to SERVING, clears `handover/state`, and leaves `current` matching the serving build, unless
\* work kept running on the serving build and the handover was deferred rather than cut it.
AlwaysRecoversToServing ==
    <>[](srv.b \in (Tested \ Broken) /\ ~srv.draining /\ srv.to = 0 /\ (cur = srv.b \/ Work(srv)) /\ ~HasState
         /\ \A a \in Procs : pc[a] = "idle")

=============================================================================
