------------------------------- MODULE Install -------------------------------
(***************************************************************************)
(* `nexus-server install <build>` (src/server/install.h, docs/builds.md   *)
(* "Install"): its own decisions above the handover. The handover's steps  *)
(* (lock, switch, drain, swap, start, rollback, crash and resume) are      *)
(* models/handover/Handover.tla; here each of its outcomes is one step.    *)
(*                                                                         *)
(* The server runs under the service manager's job (launchd's agent in    *)
(* gui/<uid>, systemd's user unit), outside it (forked from ssh or a       *)
(* room, perhaps under a supervisor of its own), or not at all. Work (a    *)
(* turn, a background agent) comes and goes while it runs. The install:    *)
(*   Inspect   sees where the server runs: outside, it must be repaired    *)
(*   Swap      a server under the job swaps to the new build in place: the *)
(*             same process, its work goes on                              *)
(*   Drain     a server outside (or one that cannot swap) ends at a quiet  *)
(*             point, no work open                                         *)
(*   Defer     work outlasts the drain: nothing is cut, the old serves on  *)
(*   StopSup   the outside supervisor is ended, its server gone by then    *)
(*   Start     the job starts the new build; install never forks one       *)
(*   Confirm   the new build serves under the job in the login session    *)
(*             (`healthy`: it passes), or install rolls back               *)
(*   Rollback  the old build serves again, through the same path           *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none" for the spec): *)
(*   fork          the start forks the server from install's own session   *)
(*   early-stop    the outside supervisor is ended before its server       *)
(*                 drained: its SIGTERM stops the server and its work      *)
(*   swap-outside  a server outside the job is swapped (it stays outside)  *)
(*   no-confirm    the handover's word is taken: ok without the confirm    *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Fault

ASSUME Fault \in {"none", "fork", "early-stop", "swap-outside", "no-confirm"}

VARIABLES pc,       \* install's step: idle, handover, stopsup, start, confirm, rollback, done
          where,    \* the server: "manager" (the job's), "outside", "none" (no server)
          build,    \* the build it runs: "old", "new", "none"
          sup,      \* a supervisor of its own runs outside the job
          work,     \* work runs in the server
          repair,   \* install saw the server outside the job
          healthy,  \* the new build passes the confirm (its session is the login session)
          forked,   \* install started a server itself
          cut,      \* work ended by something install did
          result    \* none, ok, rolledback, deferred

vars == <<pc, where, build, sup, work, repair, healthy, forked, cut, result>>

Pcs == {"idle", "handover", "stopsup", "start", "confirm", "rollback", "done"}

TypeOK ==
    /\ pc \in Pcs
    /\ where \in {"manager", "outside", "none"}
    /\ build \in {"old", "new", "none"}
    /\ sup \in BOOLEAN /\ work \in BOOLEAN /\ repair \in BOOLEAN /\ healthy \in BOOLEAN
    /\ forked \in BOOLEAN /\ cut \in BOOLEAN
    /\ result \in {"none", "ok", "rolledback", "deferred"}

Init ==
    /\ pc = "idle"
    /\ where \in {"manager", "outside", "none"}
    /\ build = IF where = "none" THEN "none" ELSE "old"
    /\ sup \in BOOLEAN /\ (sup => where = "outside")
    /\ work \in BOOLEAN /\ (work => where # "none")
    /\ repair = FALSE
    /\ healthy \in BOOLEAN
    /\ forked = FALSE /\ cut = FALSE
    /\ result = "none"

\* The person's work, whenever a server runs.
WorkStart == /\ where # "none" /\ ~work /\ work' = TRUE
             /\ UNCHANGED <<pc, where, build, sup, repair, healthy, forked, cut, result>>
WorkEnd == /\ work /\ work' = FALSE
           /\ UNCHANGED <<pc, where, build, sup, repair, healthy, forked, cut, result>>

Inspect == /\ pc = "idle"
           /\ repair' = (where = "outside")
           /\ pc' = "handover"
           /\ UNCHANGED <<where, build, sup, work, healthy, forked, cut, result>>

Swap == /\ pc = "handover" /\ where # "none" /\ build = "old"
        /\ (~repair \/ Fault = "swap-outside")
        /\ build' = "new" /\ pc' = "confirm"
        /\ UNCHANGED <<where, sup, work, repair, healthy, forked, cut, result>>

Drain == /\ pc = "handover" /\ where # "none" /\ ~work
         /\ where' = "none" /\ build' = "none"
         /\ pc' = IF sup THEN "stopsup" ELSE "start"
         /\ UNCHANGED <<sup, work, repair, healthy, forked, cut, result>>

Defer == /\ pc = "handover" /\ where # "none" /\ work
         /\ pc' = "done" /\ result' = "deferred"
         /\ UNCHANGED <<where, build, sup, work, repair, healthy, forked, cut>>

NoServer == /\ pc = "handover" /\ where = "none"
            /\ pc' = "start"
            /\ UNCHANGED <<where, build, sup, work, repair, healthy, forked, cut, result>>

\* The planted bug: the outside supervisor ended while its server serves; its SIGTERM stops the server and its work.
EarlyStop == /\ Fault = "early-stop" /\ pc = "handover" /\ sup /\ where # "none"
             /\ sup' = FALSE /\ where' = "none" /\ build' = "none" /\ work' = FALSE
             /\ cut' = (cut \/ work)
             /\ pc' = "start"
             /\ UNCHANGED <<repair, healthy, forked, result>>

StopSup == /\ pc = "stopsup" /\ where = "none"
           /\ sup' = FALSE /\ pc' = "start"
           /\ UNCHANGED <<where, build, work, repair, healthy, forked, cut, result>>

Start == /\ pc = "start"
         /\ where' = IF Fault = "fork" THEN "outside" ELSE "manager"
         /\ forked' = (forked \/ Fault = "fork")
         /\ build' = "new" /\ pc' = "confirm"
         /\ UNCHANGED <<sup, work, repair, healthy, cut, result>>

Passes == where = "manager" /\ build = "new" /\ healthy

Confirm == /\ pc = "confirm"
           /\ IF Passes \/ Fault = "no-confirm"
                 THEN pc' = "done" /\ result' = "ok"
                 ELSE pc' = "rollback" /\ result' = result
           /\ UNCHANGED <<where, build, sup, work, repair, healthy, forked, cut>>

\* Back to the old build through the same path: in place where a server runs (its work goes on), or started by the job.
Rollback == /\ pc = "rollback"
            /\ build' = "old"
            /\ where' = IF where = "none" THEN "manager" ELSE where
            /\ pc' = "done" /\ result' = "rolledback"
            /\ UNCHANGED <<sup, work, repair, healthy, forked, cut>>

Step == Inspect \/ Swap \/ Drain \/ Defer \/ NoServer \/ EarlyStop \/ StopSup \/ Start \/ Confirm \/ Rollback

Next == Step \/ WorkStart \/ WorkEnd

Spec == Init /\ [][Next]_vars /\ WF_vars(Step)

\* Install never starts a server itself: the server is the job's, or the same process after a swap.
NeverForks == ~forked
\* Nothing install does ends work: a server it replaces is swapped with its work, or drains at a quiet point.
NeverCutsWork == ~cut
\* Installed means serving the new build under the job, confirmed.
OkIsConfirmed == result = "ok" => Passes
\* A build that passes the confirm is installed, or deferred while work runs: a server outside the job is repaired.
HealthyInstalls == (pc = "done" /\ healthy) => result \in {"ok", "deferred"}
\* The install ends.
Ends == <>(pc = "done")

=============================================================================
