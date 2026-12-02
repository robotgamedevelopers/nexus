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
(* group ends, every process seen gets SIGTERM (a job may ignore it), and  *)
(* after the grace every one still running gets SIGKILL (Sweep).           *)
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
(* Bug puts back the code before 2026-12-02: "group_only" signals only the *)
(* driver's group and follows nothing (NoGhost); "quiet_ignores_tasks" is  *)
(* a quiet point blind to background tasks, as it was for a Monitor        *)
(* (QuietMeansNoJobs).                                                     *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Procs, Jobs, Bug

ASSUME Jobs \subseteq Procs
ASSUME Bug \in {"none", "group_only", "quiet_ignores_tasks"}

VARIABLES
    drv,        \* "running", "ending" (signalled, the sweep to come), "gone"
    started,    \* every process the driver's session has started
    live,       \* the ones running
    attached,   \* the running ones still descending from the driver
    seen,       \* the server's tracked set
    turn,       \* a turn is open
    srv,        \* "serving", "drained" (exited at a quiet point)
    cut         \* ghost: a quiet point came while background work ran

vars == <<drv, started, live, attached, seen, turn, srv, cut>>

Init ==
    /\ drv = "running" /\ started = {} /\ live = {} /\ attached = {} /\ seen = {}
    /\ turn = FALSE /\ srv = "serving" /\ cut = FALSE

\* The background tasks the driver reports: each job while it runs.
Reported == live \cap Jobs

Quiet == ~turn /\ (Reported = {} \/ Bug = "quiet_ignores_tasks")

Start(p) ==
    /\ drv = "running" /\ p \notin started
    /\ started' = started \cup {p} /\ live' = live \cup {p} /\ attached' = attached \cup {p}
    /\ UNCHANGED <<drv, seen, turn, srv, cut>>

\* The harness that started job p is replaced (or ends): p runs on, reparented to init.
Orphan(p) ==
    /\ drv = "running" /\ p \in attached \cap Jobs \cap seen
    /\ attached' = attached \ {p}
    /\ UNCHANGED <<drv, started, live, seen, turn, srv, cut>>

Exit(p) ==
    /\ p \in live
    /\ live' = live \ {p} /\ attached' = attached \ {p}
    /\ UNCHANGED <<drv, started, seen, turn, srv, cut>>

LookNow == (seen \cap live) \cup attached

Look ==
    /\ drv = "running" /\ Bug # "group_only"
    /\ seen' = LookNow
    /\ UNCHANGED <<drv, started, live, attached, turn, srv, cut>>

Turn == drv = "running" /\ turn' = ~turn /\ UNCHANGED <<drv, started, live, attached, seen, srv, cut>>

\* A drain's pass: it exits at a quiet point.
Drain ==
    /\ srv = "serving" /\ drv = "running" /\ Quiet
    /\ srv' = "drained" /\ cut' = (cut \/ live \cap Jobs # {})
    /\ UNCHANGED <<drv, started, live, attached, seen, turn>>

\* The driver ends, from `before` (the set the server holds for it): its group ends, the rest is orphaned, every process
\* the server has seen gets SIGTERM, and those that ignore it run on to the sweep.
Ending(before) ==
    LET left == live \cap Jobs
        tracked == IF Bug = "group_only" THEN {} ELSE before \cap left
    IN /\ \E stay \in SUBSET tracked : live' = (left \ tracked) \cup stay
       /\ seen' = tracked /\ attached' = {} /\ drv' = "ending" /\ turn' = FALSE
       /\ UNCHANGED <<started, srv, cut>>

\* Nexus ends it (a restart, an install, a retirement, a stop): the tree is looked at first, while the driver holds it.
End == drv = "running" /\ Ending(IF Bug = "group_only" THEN {} ELSE LookNow)

\* It dies by itself: only the last look's set (assumed whole).
Crash == drv = "running" /\ attached \subseteq seen /\ Ending(seen)

\* The grace has passed: SIGKILL for every process seen that still runs.
Sweep ==
    /\ drv = "ending"
    /\ live' = live \ seen /\ seen' = {} /\ drv' = "gone"
    /\ UNCHANGED <<started, attached, turn, srv, cut>>

\* A next driver for the session (the next prompt; after a drain, under the next server): a fresh tree.
Again ==
    /\ drv = "gone"
    /\ drv' = "running" /\ started' = {} /\ attached' = {} /\ seen' = {} /\ turn' = FALSE /\ srv' = "serving"
    /\ UNCHANGED <<live, cut>>

Next ==
    \/ \E p \in Procs : Start(p) \/ Orphan(p) \/ Exit(p)
    \/ Look \/ Turn \/ Drain \/ End \/ Crash \/ Sweep \/ Again

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ drv \in {"running", "ending", "gone"} /\ started \subseteq Procs /\ live \subseteq started
    /\ attached \subseteq live /\ seen \subseteq Procs /\ turn \in BOOLEAN /\ srv \in {"serving", "drained"}
    /\ cut \in BOOLEAN

\* No process of an ended driver survives: once its end is done, nothing it started runs.
NoGhost == drv = "gone" => live = {}

\* A quiet point never coincides with running background work.
QuietMeansNoJobs == ~cut

=============================================================================
