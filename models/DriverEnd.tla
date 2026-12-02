------------------------------ MODULE DriverEnd ------------------------------
(***************************************************************************)
(* The end of a driver and everything it started, and the quiet point's    *)
(* view of its background work (src/server/driver_jobs.h track, planEnd,   *)
(* holdsWork; Drivers::lookAtTrees, endTree, sweep; drain.h drainVerdict;  *)
(* docs/continuity.md).                                                    *)
(*                                                                         *)
(* One driver. Its harness (Procs \ Jobs) runs in the driver's process     *)
(* group and ends with it. Its background jobs (Jobs: shells, monitors,    *)
(* what they run) each lead a group of their own, as Claude Code starts    *)
(* them, so a signal to the driver's group never reaches them; a harness   *)
(* replaced or crashed leaves them orphaned (no longer descendants of the  *)
(* driver), still running. The server looks at the driver's tree (Look,    *)
(* every kJobRefreshMs, and at every end it makes) and keeps each process  *)
(* it has seen while that process lives. Ending the driver: the driver's   *)
(* group ends, every job seen gets SIGTERM (a job may ignore it), and     *)
(* after the grace every one still running gets SIGKILL (Sweep). Never    *)
(* signalled: nexus's own program (an install the AI ran, Inst) and a     *)
(* daemon that left its job's group (Det).                                *)
(*                                                                         *)
(* The limit, assumed and said in docs/continuity.md: a job is orphaned    *)
(* only once a look has seen it (Orphan), and a driver dies by itself      *)
(* (Crash) only when the last look saw its whole tree; the Claude driver   *)
(* stops every task of a harness it replaces before closing it.            *)
(*                                                                         *)
(* The quiet point (a drain's exit) waits for an open turn and for every   *)
(* background task the driver reports; the driver reports each job while   *)
(* it runs (Claude: task_started to task_notification, a Monitor among     *)
(* them since 2026-12-02).                                                 *)
(*                                                                         *)
(* Bug puts back older code: "whole_tree" signals every process seen     *)
(* (Spared: the AI's own install was killed, cold review 2026-12-02);     *)
(* "group_only" signals only the                                          *)
(* driver's group and follows nothing (NoGhost); "quiet_ignores_tasks" is  *)
(* a quiet point blind to background tasks, as it was for a Monitor        *)
(* (QuietMeansNoJobs).                                                     *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Procs, Jobs, Inst, Det, Bug

ASSUME Jobs \subseteq Procs /\ Inst \in Procs \ Jobs /\ Det \in Procs \ (Jobs \cup {Inst})
ASSUME Bug \in {"none", "group_only", "quiet_ignores_tasks", "whole_tree"}

\* The harness: what runs in the driver's own group, and ends with it.
Harness == Procs \ (Jobs \cup {Inst, Det})

VARIABLES
    drv,        \* "running", "ending" (signalled, the sweep to come), "gone"
    started,    \* every process the driver's session has started
    live,       \* the ones running
    attached,   \* the running ones still descending from the driver
    seen,       \* the server's tracked set
    turn,       \* a turn is open
    srv,        \* "serving", "drained" (exited at a quiet point)
    cut,        \* ghost: a quiet point came while background work ran
    hit         \* ghost: an end signalled nexus's own program (an install the AI ran) or a daemon

vars == <<drv, started, live, attached, seen, turn, srv, cut, hit>>

Init ==
    /\ drv = "running" /\ started = {} /\ live = {} /\ attached = {} /\ seen = {}
    /\ turn = FALSE /\ srv = "serving" /\ cut = FALSE /\ hit = FALSE

\* The background tasks the driver reports: each job while it runs.
Reported == live \cap Jobs

Quiet == ~turn /\ (Reported = {} \/ Bug = "quiet_ignores_tasks")

\* A process starts: the harness, a job (a group of its own, under the harness), or, under a running job, an install
\* the AI ran (nexus's own program, in the job's group) or a daemon that leaves the job's group (setsid).
Start(p) ==
    /\ drv = "running" /\ p \notin started
    /\ p \in {Inst, Det} => attached \cap Jobs # {}
    /\ started' = started \cup {p} /\ live' = live \cup {p} /\ attached' = attached \cup {p}
    /\ UNCHANGED <<drv, seen, turn, srv, cut, hit>>

\* The harness that started job p is replaced (or ends): p runs on, reparented to init.
Orphan(p) ==
    /\ drv = "running" /\ p \in attached \cap Jobs \cap seen
    /\ attached' = attached \ {p}
    /\ UNCHANGED <<drv, started, live, seen, turn, srv, cut, hit>>

Exit(p) ==
    /\ p \in live
    /\ live' = live \ {p} /\ attached' = attached \ {p}
    /\ UNCHANGED <<drv, started, seen, turn, srv, cut, hit>>

LookNow == (seen \cap live) \cup attached

Look ==
    /\ drv = "running" /\ Bug # "group_only"
    /\ seen' = LookNow
    /\ UNCHANGED <<drv, started, live, attached, turn, srv, cut, hit>>

Turn == drv = "running" /\ turn' = ~turn /\ UNCHANGED <<drv, started, live, attached, seen, srv, cut, hit>>

\* A drain's pass: it exits at a quiet point.
Drain ==
    /\ srv = "serving" /\ drv = "running" /\ Quiet
    /\ srv' = "drained" /\ cut' = (cut \/ live \cap Jobs # {})
    /\ UNCHANGED <<drv, started, live, attached, seen, turn, hit>>

\* The driver ends, from `before` (the set the server holds for it): its group (the harness) ends; of the rest, the
\* jobs it has seen get SIGTERM (planEnd: the jobs' groups, never nexus's program nor a daemon), and those that ignore
\* it run on to the sweep. "whole_tree" signals every process seen, as the code did before the cold review.
Ending(before) ==
    LET left == live \ Harness
        targets == IF Bug = "group_only" THEN {}
                   ELSE IF Bug = "whole_tree" THEN before \cap left
                   ELSE before \cap left \cap Jobs
    IN /\ \E stay \in SUBSET (targets \cap Jobs) : live' = (left \ targets) \cup stay
       /\ seen' = targets /\ attached' = {} /\ drv' = "ending" /\ turn' = FALSE
       /\ hit' = (hit \/ targets \cap {Inst, Det} # {})
       /\ UNCHANGED <<started, srv, cut>>

\* Nexus ends it (a restart, an install, a retirement, a stop): the tree is looked at first, while the driver holds it.
End == drv = "running" /\ Ending(IF Bug = "group_only" THEN {} ELSE LookNow)

\* It dies by itself: only the last look's set (assumed whole).
Crash == drv = "running" /\ attached \subseteq seen /\ Ending(seen)

\* The grace has passed: SIGKILL for every target that still runs.
Sweep ==
    /\ drv = "ending"
    /\ live' = live \ seen /\ seen' = {} /\ drv' = "gone"
    /\ UNCHANGED <<started, attached, turn, srv, cut, hit>>

\* A next driver for the session (the next prompt; after a drain, under the next server): a fresh tree. What was spared
\* (an install, a daemon) runs on.
Again ==
    /\ drv = "gone"
    /\ drv' = "running" /\ started' = {} /\ attached' = {} /\ seen' = {} /\ turn' = FALSE /\ srv' = "serving"
    /\ UNCHANGED <<live, cut, hit>>

Next ==
    \/ \E p \in Procs : Start(p) \/ Orphan(p) \/ Exit(p)
    \/ Look \/ Turn \/ Drain \/ End \/ Crash \/ Sweep \/ Again

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ drv \in {"running", "ending", "gone"} /\ started \subseteq Procs /\ live \subseteq Procs
    /\ attached \subseteq live /\ seen \subseteq Procs /\ turn \in BOOLEAN /\ srv \in {"serving", "drained"}
    /\ cut \in BOOLEAN /\ hit \in BOOLEAN

\* No background job of an ended driver survives: once its end is done, no job it started runs, nor its harness.
NoGhost == drv = "gone" => live \cap (Jobs \cup Harness) = {}

\* A quiet point never coincides with running background work.
QuietMeansNoJobs == ~cut

\* A driver's end never signals nexus's own program (an install, a stop, a handover the AI ran) or a daemon that left
\* its job's group.
Spared == ~hit

=============================================================================
