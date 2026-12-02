------------------------------- MODULE Install -------------------------------
(***************************************************************************)
(* `nexus-server install <build>` (src/server/install.h, docs/builds.md   *)
(* "Install"): its own decisions above the handover. The handover's steps  *)
(* (lock, switch, drain, swap, start, crash and resume) are                *)
(* models/handover/Handover.tla; here each of its outcomes is one step.    *)
(*                                                                         *)
(* Install updates the build: swap to it, or start it, then look once      *)
(* whether it serves. It never puts another build back by itself: a target *)
(* that does not come up is a loud failure naming the one command that     *)
(* puts the build before back (Glenn, 2026-12-01: "just update the build").*)
(*                                                                         *)
(* The server runs under the service manager's job (launchd's agent in    *)
(* gui/<uid>, systemd's user unit), outside it (forked from ssh or a       *)
(* room, perhaps under a supervisor of its own), or not at all. The job's  *)
(* supervisor may be from before the swap (`stale`: its build states no   *)
(* supervise-swap): it judges its child by the build it spawned, so it     *)
(* drains a swapped server as stale (the studio, 2026-11-30). The build    *)
(* before may take a swap or not (`oldSwaps`). The job's supervisor may be *)
(* of another build than the target (`reads` FALSE): started on a target   *)
(* whose files it cannot read, it halts and nothing serves (`halted`; the  *)
(* studio, 2026-11-30). `intr` is install --interrupt: the operator's      *)
(* override, which never asks a swap and stops work a drain would wait     *)
(* for. `boots` is whether the target comes up at all. Work (a turn, a     *)
(* background agent) comes and goes while a server runs. The install:     *)
(*   Inspect   sees where the server runs: outside, it must be repaired    *)
(*   Swap      a server under the job, whose build takes a swap and whose  *)
(*             supervisor keeps one, swaps to the new build in place: the  *)
(*             same process, its work goes on (a target that does not boot *)
(*             crashes once exec'd, as any crash does)                     *)
(*   Drain     any other ends at a quiet point, no work open               *)
(*   Defer     work outlasts the drain: nothing is cut, the old serves on  *)
(*   Interrupt with --interrupt, work that outlasts the drain's grace is   *)
(*             stopped: the operator asked for it (never `cut`)            *)
(*   StopSup   the outside supervisor, or the job's one when it is stale,  *)
(*             of another build, or the install is --interrupt, is ended,  *)
(*             its server gone by then                                     *)
(*   Start     the job starts the new build; install never forks one      *)
(*   Check     the new build serves under the job, not draining: ok; else *)
(*             failed, said (exit 1, the command that puts the build      *)
(*             before back named)                                          *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none" for the spec): *)
(*   fork           the start forks the server from install's own session  *)
(*   early-stop     the outside supervisor is ended before its server      *)
(*                  drained: its SIGTERM stops the server and its work     *)
(*   swap-outside   a server outside the job is swapped (it stays outside, *)
(*                  OkIsServing)                                           *)
(*   no-check       the handover's word is taken: ok without looking       *)
(*                  (OkIsServing)                                          *)
(*   swap-stale     a swap under a stale supervisor: it drains the swapped *)
(*                  server, and a target that boots is not installed       *)
(*                  (BootsInstalls)                                        *)
(*   interrupt-swaps --interrupt asks a swap (InterruptNeverSwaps)         *)
(*   keep-unreader  the job's supervisor of another build is kept to start *)
(*                  the target: it halts (NeverHalts)                      *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Fault

ASSUME Fault \in {"none", "fork", "early-stop", "swap-outside", "no-check", "swap-stale", "interrupt-swaps",
                  "keep-unreader"}

VARIABLES pc,       \* install's step: idle, handover, stopsup, start, check, done
          where,    \* the server: "manager" (the job's), "outside", "none" (no server)
          build,    \* the build it runs: "old", "new", "none"
          sup,      \* a supervisor of its own runs outside the job
          stale,    \* the job's supervisor is from before the swap
          oldSwaps, \* the build before takes a swap (states server-swap)
          draining, \* the server is draining (a stale supervisor drained a swapped server)
          work,     \* work runs in the server
          repair,   \* install saw the server outside the job
          boots,    \* the new build comes up when it is swapped to or started
          forked,   \* install started a server itself
          cut,      \* work ended by something install did
          result,   \* none, ok, deferred, failed
          intr,     \* install --interrupt
          reads,    \* the job's supervisor is of the target's build: it reads the target's files
          halted    \* a supervisor started the target, could not read it, and halted: nothing serves

vars == <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, boots, forked, cut, result, intr, reads,
          halted>>

Pcs == {"idle", "handover", "stopsup", "start", "check", "done"}

TypeOK ==
    /\ pc \in Pcs
    /\ where \in {"manager", "outside", "none"}
    /\ build \in {"old", "new", "none"}
    /\ sup \in BOOLEAN /\ stale \in BOOLEAN /\ oldSwaps \in BOOLEAN /\ draining \in BOOLEAN
    /\ work \in BOOLEAN /\ repair \in BOOLEAN /\ boots \in BOOLEAN
    /\ forked \in BOOLEAN /\ cut \in BOOLEAN
    /\ result \in {"none", "ok", "deferred", "failed"}
    /\ intr \in BOOLEAN /\ reads \in BOOLEAN /\ halted \in BOOLEAN

Init ==
    /\ pc = "idle"
    /\ where \in {"manager", "outside", "none"}
    /\ build = IF where = "none" THEN "none" ELSE "old"
    /\ sup \in BOOLEAN /\ (sup => where = "outside")
    /\ stale \in BOOLEAN /\ oldSwaps \in BOOLEAN /\ draining = FALSE
    /\ work \in BOOLEAN /\ (work => where # "none")
    /\ repair = FALSE
    /\ boots \in BOOLEAN
    /\ forked = FALSE /\ cut = FALSE
    /\ result = "none"
    /\ intr \in BOOLEAN /\ reads \in BOOLEAN /\ halted = FALSE

\* The person's work, whenever a server runs.
WorkStart == /\ where # "none" /\ ~work /\ work' = TRUE
             /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, repair, boots, forked, cut, result,
                            intr, reads, halted>>
WorkEnd == /\ work /\ work' = FALSE
           /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, repair, boots, forked, cut, result,
                          intr, reads, halted>>

Inspect == /\ pc = "idle"
           /\ repair' = (where = "outside")
           /\ pc' = "handover"
           /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, boots, forked, cut, result, intr,
                          reads, halted>>

\* In place: the same process, its work goes on. A stale supervisor (swap-stale only) sees its child serve a build it
\* did not spawn and drains it. A target that does not boot crashes once exec'd, its work with it, as any crash: the
\* build's doing, not install's (cut stays). Whatever the handover then does about it, install looks once and fails.
Swap == /\ pc = "handover" /\ where # "none" /\ build = "old" /\ oldSwaps
        /\ (~repair \/ Fault = "swap-outside")
        /\ (~stale \/ Fault = "swap-stale")
        /\ (~intr \/ Fault = "interrupt-swaps")
        /\ IF boots
              THEN /\ build' = "new" /\ draining' = stale
                   /\ UNCHANGED <<where, work>>
              ELSE /\ where' = "none" /\ build' = "none" /\ work' = FALSE
                   /\ UNCHANGED draining
        /\ pc' = "check"
        /\ UNCHANGED <<sup, stale, oldSwaps, repair, boots, forked, cut, result, intr, reads, halted>>

\* Whether the server's going leaves a supervisor to end before the job starts the target: one outside the job, the
\* job's from before the swap, the job's of another build (it would start a target it may not read), or any under
\* --interrupt (the operator's override starts the target under a supervisor of its own build).
EndsSup == sup \/ stale \/ intr \/ (~reads /\ Fault # "keep-unreader")

Drain == /\ pc = "handover" /\ where # "none" /\ ~work
         /\ where' = "none" /\ build' = "none"
         /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
         /\ UNCHANGED <<sup, stale, oldSwaps, draining, work, repair, boots, forked, cut, result, intr, reads, halted>>

Defer == /\ pc = "handover" /\ where # "none" /\ work /\ ~intr
         /\ pc' = "done" /\ result' = "deferred"
         /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, boots, forked, cut, intr, reads,
                        halted>>

NoServer == /\ pc = "handover" /\ where = "none"
            /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
            /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, boots, forked, cut, result,
                           intr, reads, halted>>

\* --interrupt: work that outlasts the drain's grace is stopped, as the operator asked; not install's doing (cut).
Interrupt == /\ pc = "handover" /\ where # "none" /\ work /\ intr
             /\ where' = "none" /\ build' = "none" /\ work' = FALSE
             /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
             /\ UNCHANGED <<sup, stale, oldSwaps, draining, repair, boots, forked, cut, result, intr, reads, halted>>

\* The planted bug: the outside supervisor ended while its server serves; its SIGTERM stops the server and its work.
EarlyStop == /\ Fault = "early-stop" /\ pc = "handover" /\ sup /\ where # "none"
             /\ sup' = FALSE /\ where' = "none" /\ build' = "none" /\ work' = FALSE
             /\ cut' = (cut \/ work)
             /\ pc' = "start"
             /\ UNCHANGED <<stale, oldSwaps, draining, repair, boots, forked, result, intr, reads, halted>>

\* Every supervisor that would bring the server back up outside the job, or keep a swap from it, ended once the server
\* has gone: nothing it ran ends.
StopSup == /\ pc = "stopsup" /\ where = "none"
           /\ sup' = FALSE /\ stale' = FALSE /\ reads' = TRUE /\ pc' = "start"
           /\ UNCHANGED <<where, build, oldSwaps, draining, work, repair, boots, forked, cut, result, intr, halted>>

\* The job's supervisor starts the target. One of another build that cannot read it finds it damaged, stops it and
\* halts (the studio, 2026-11-30): nothing serves. A target that does not boot never serves.
Start == /\ pc = "start"
         /\ IF (reads \/ Fault = "fork") /\ boots
               THEN /\ where' = IF Fault = "fork" THEN "outside" ELSE "manager"
                    /\ build' = "new" /\ halted' = halted
               ELSE /\ where' = "none" /\ build' = "none"
                    /\ halted' = (halted \/ (~reads /\ Fault # "fork"))
         /\ forked' = (forked \/ Fault = "fork")
         /\ pc' = "check"
         /\ stale' = FALSE /\ draining' = FALSE
         /\ UNCHANGED <<sup, oldSwaps, work, repair, boots, cut, result, intr, reads>>

\* What install's check reads: the target serves, not draining. (Where it runs is not asked: install never forks,
\* so a server it started is the job's.)
Serves == build = "new" /\ ~draining

\* One look: it serves, or install fails saying so. The planted no-check takes the handover's word.
Check == /\ pc = "check"
         /\ pc' = "done"
         /\ result' = IF Serves \/ Fault = "no-check" THEN "ok" ELSE "failed"
         /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, boots, forked, cut, intr, reads,
                        halted>>

Step == Inspect \/ Swap \/ Drain \/ Defer \/ Interrupt \/ NoServer \/ EarlyStop \/ StopSup \/ Start \/ Check

Next == Step \/ WorkStart \/ WorkEnd

Spec == Init /\ [][Next]_vars /\ WF_vars(Step)

\* Install never starts a server itself: the server is the job's, or the same process after a swap.
NeverForks == ~forked
\* Nothing install does ends work: a server it replaces is swapped with its work, or drains at a quiet point.
NeverCutsWork == ~cut
\* Installed means the new build serves under the job, not draining.
OkIsServing == result = "ok" => (where = "manager" /\ build = "new" /\ ~draining)
\* A target that comes up is installed, or deferred while work runs: a server outside the job is repaired, and a server
\* that serves the target under the job is never drained by a supervisor from before the swap.
BootsInstalls == (pc = "done" /\ boots) => result \in {"ok", "deferred"}
\* A target that does not come up is never taken as installed: install fails, and says so.
NoBootFails == (pc = "done" /\ ~boots) => result \in {"failed", "deferred"}
\* A supervisor that cannot read the target never starts it: nothing halts for an install.
NeverHalts == ~halted
\* install --interrupt never asks a swap: the same process never goes from the build before to the target.
InterruptNeverSwaps == [][(intr /\ where # "none" /\ build = "old" /\ build' = "new") => FALSE]_vars
\* The install ends.
Ends == <>(pc = "done")

=============================================================================
