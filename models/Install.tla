------------------------------- MODULE Install -------------------------------
(***************************************************************************)
(* `nexus-server install <build>` (src/server/install.h, docs/builds.md   *)
(* "Install"): its own decisions above the handover. The handover's steps  *)
(* (lock, switch, drain, swap, start, rollback, crash and resume) are      *)
(* models/handover/Handover.tla; here each of its outcomes is one step.    *)
(*                                                                         *)
(* The server runs under the service manager's job (launchd's agent in    *)
(* gui/<uid>, systemd's user unit), outside it (forked from ssh or a       *)
(* room, perhaps under a supervisor of its own), or not at all. The job's  *)
(* supervisor may be from before the swap (`stale`: its build states no   *)
(* supervise-swap): it judges its child by the build it spawned, so it     *)
(* drains a swapped server as stale, and kills it with its work at the     *)
(* drain's deadline (the studio, 2026-11-30). The build before may take a  *)
(* swap or not (`oldSwaps`: it states server-swap). The job's supervisor   *)
(* may be of another build than the target (`reads` FALSE): started on a     *)
(* target whose files it cannot read, it finds them damaged, stops what it *)
(* started and halts, and nothing serves (`halted`; the studio,            *)
(* 2026-11-30). `intr` is install --interrupt: the operator's override, which *)
(* never asks a swap and stops work a drain would wait for. Work (a turn, *)
(* a background agent) comes and goes while a server runs. The install:   *)
(*   Inspect   sees where the server runs: outside, it must be repaired    *)
(*   Swap      a server under the job, whose build takes a swap and whose  *)
(*             supervisor keeps one, swaps to the new build in place: the  *)
(*             same process, its work goes on                              *)
(*   Drain     any other ends at a quiet point, no work open               *)
(*   Defer     work outlasts the drain: nothing is cut, the old serves on  *)
(*   Interrupt with --interrupt, work that outlasts the drain's grace is   *)
(*             stopped: the operator asked for it (never `cut`)              *)
(*   StopSup   the outside supervisor, or the job's one when it is stale,  *)
(*             of another build, or the install is --interrupt, is ended,  *)
(*             its server gone by then                                     *)
(*   Start     the job starts the new build under a supervisor of the      *)
(*             current build; install never forks one                      *)
(*   Confirm   the new build serves under the job in the login session    *)
(*             (`healthy`), not draining; or install rolls back            *)
(*   Canary    each AI's driver of the new build is started far enough to *)
(*             list its tools and pass its check, with no provider call;   *)
(*             an AI that was ready before and is not now (`breaks`) and   *)
(*             the install rolls back, unless --force (`force`). It runs   *)
(*             the new build's drivers, never the ones the server adopted  *)
(*             through the swap (`adopted`), which still run the old code  *)
(*             (Emma, 2026-12-01: a broken schema hid in an adopted driver *)
(*             until it retired)                                           *)
(*   Rollback  only by a swap back, the work going on; a swap back that    *)
(*             never reaches its swap point is given up (Stuck). A server  *)
(*             that cannot be swapped back is left serving the target:     *)
(*             install fails loudly and nothing is stopped                 *)
(*                                                                         *)
(* The drivers (drv, one stands for each): the server's driver up at       *)
(* Inspect ("up") or none. A swap carries it, the same process. The image  *)
(* swapped to adopted it from the build before, so it retires it at its   *)
(* next idle point when its harness reports all its work and its AI does  *)
(* not hold it (retirable): RetireAtIdle, by StaleRetire.tla's Retires,    *)
(* the rule Supervisor.tla's RetireStale takes; and it names that process  *)
(* as retired in its processes answer ("retired"). A driver may also end   *)
(* for another reason while install runs (a crash, its harness's exit:     *)
(* DriverLost, "lost"). The confirm takes a driver as gone through the     *)
(* swap by StaleRetire.tla's WentThrough: the same process, or the one the *)
(* server names as retired (DriversThrough); a lost one fails it. The     *)
(* canary is apart: it starts the new build's drivers for itself, and a    *)
(* retirement only hastens what it checks. A retirement by the image      *)
(* before the swap is not modelled: a build of the server swapped from    *)
(* before 2026-12-01 retires nothing, and a later one that retires a stale *)
(* driver between install's inspect and its swap request rolls the        *)
(* install back with nothing cut (docs/builds.md).                         *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness ("none" for the spec): *)
(*   fork           the start forks the server from install's own session  *)
(*   early-stop     the outside supervisor is ended before its server      *)
(*                  drained: its SIGTERM stops the server and its work     *)
(*   swap-outside   a server outside the job is swapped (it stays outside) *)
(*   no-confirm     the handover's word is taken: ok without the confirm   *)
(*   swap-stale     a swap under a stale supervisor: it drains the swapped *)
(*                  server, and the confirm refuses a server that serves   *)
(*                  the target (HealthyInstalls)                           *)
(*   rollback-stop  a rollback that cannot swap hands over anyway: the     *)
(*                  server is stopped and started on the old build, and    *)
(*                  its work is cut (NeverCutsWork)                        *)
(*   interrupt-swaps --interrupt asks a swap (InterruptNeverSwaps)         *)
(*   keep-unreader  the job's supervisor of another build is kept to start *)
(*                  the target: it halts (NeverHalts)                      *)
(*   no-canary      the confirm's word is taken: a build that stops an AI  *)
(*                  stays installed (BrokenNeverKept)                      *)
(*   canary-adopted the canary looks at the drivers the server runs, which *)
(*                  after a swap are the adopted old ones: a build that    *)
(*                  stops an AI stays installed (BrokenNeverKept)          *)
(*   retired-lost   the confirm takes a driver the target retired at idle  *)
(*                  as lost in the swap, and rolls back (HealthyInstalls;  *)
(*                  the studio, 2026-12-01)                                *)
(*   lost-accepted  the confirm takes a driver gone for any reason as gone *)
(*                  through the swap (OkIsConfirmed)                       *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Fault

ASSUME Fault \in {"none", "fork", "early-stop", "swap-outside", "no-confirm", "swap-stale", "rollback-stop",
                  "interrupt-swaps", "keep-unreader", "no-canary", "canary-adopted", "retired-lost", "lost-accepted"}

SR == INSTANCE StaleRetire

VARIABLES pc,       \* install's step: idle, handover, stopsup, start, confirm, rollback, done
          where,    \* the server: "manager" (the job's), "outside", "none" (no server)
          build,    \* the build it runs: "old", "new", "none"
          sup,      \* a supervisor of its own runs outside the job
          stale,    \* the job's supervisor is from before the swap
          oldSwaps, \* the build before takes a swap (states server-swap)
          draining, \* the server is draining (a stale supervisor drained a swapped server)
          work,     \* work runs in the server
          repair,   \* install saw the server outside the job
          healthy,  \* the new build passes the confirm (its session is the login session)
          forked,   \* install started a server itself
          cut,      \* work ended by something install did
          result,   \* none, ok, rolledback, deferred, failed
          intr,     \* install --interrupt
          reads,    \* the job's supervisor is of the target's build: it reads the target's files
          halted,   \* a supervisor started the target, could not read it, and halted: nothing serves
          breaks,   \* the new build's drivers leave an AI that was ready before not ready (one served before)
          force,    \* install --force: kept even so
          adopted,  \* the server's drivers were adopted through a swap: they run the build before's code
          drv,      \* the server's driver: "none", "up" (the process up at Inspect), "retired" (at idle by the target,
                    \* named in its processes answer), "lost" (ended for another reason)
          retirable \* its harness reports all its work and its AI does not hold it (retire-at-idle, retire_at_idle)

vars == <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr, reads,
          halted, breaks, force, adopted, drv, retirable>>

Pcs == {"idle", "handover", "stopsup", "start", "confirm", "canary", "rollback", "done"}

TypeOK ==
    /\ pc \in Pcs
    /\ where \in {"manager", "outside", "none"}
    /\ build \in {"old", "new", "none"}
    /\ sup \in BOOLEAN /\ stale \in BOOLEAN /\ oldSwaps \in BOOLEAN /\ draining \in BOOLEAN
    /\ work \in BOOLEAN /\ repair \in BOOLEAN /\ healthy \in BOOLEAN
    /\ forked \in BOOLEAN /\ cut \in BOOLEAN
    /\ result \in {"none", "ok", "rolledback", "deferred", "failed"}
    /\ intr \in BOOLEAN /\ reads \in BOOLEAN /\ halted \in BOOLEAN
    /\ breaks \in BOOLEAN /\ force \in BOOLEAN /\ adopted \in BOOLEAN
    /\ drv \in {"none", "up", "retired", "lost"} /\ retirable \in BOOLEAN

Init ==
    /\ pc = "idle"
    /\ where \in {"manager", "outside", "none"}
    /\ build = IF where = "none" THEN "none" ELSE "old"
    /\ sup \in BOOLEAN /\ (sup => where = "outside")
    /\ stale \in BOOLEAN /\ oldSwaps \in BOOLEAN /\ draining = FALSE
    /\ work \in BOOLEAN /\ (work => where # "none")
    /\ repair = FALSE
    /\ healthy \in BOOLEAN
    /\ forked = FALSE /\ cut = FALSE
    /\ result = "none"
    /\ intr \in BOOLEAN /\ reads \in BOOLEAN /\ halted = FALSE
    /\ breaks \in BOOLEAN /\ (breaks => where # "none") /\ force \in BOOLEAN /\ adopted = FALSE
    /\ drv \in {"none", "up"} /\ (drv = "up" => where # "none") /\ retirable \in BOOLEAN

\* What no step changes: the world's verdict on the new build's drivers, --force, and whether the server's driver is
\* retired at idle.
fixed == <<breaks, force, retirable>>

\* The person's work, whenever a server runs.
WorkStart == /\ where # "none" /\ ~work /\ work' = TRUE
             /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, repair, healthy, forked, cut, result,
                            intr, reads, halted, adopted, drv>> /\ UNCHANGED fixed
WorkEnd == /\ work /\ work' = FALSE
           /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, repair, healthy, forked, cut, result,
                          intr, reads, halted, adopted, drv>> /\ UNCHANGED fixed

Inspect == /\ pc = "idle"
           /\ repair' = (where = "outside")
           /\ pc' = "handover"
           /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, healthy, forked, cut, result, intr,
                          reads, halted, adopted, drv>> /\ UNCHANGED fixed

\* In place: the same process, its work goes on, and its drivers are adopted: they still run the build before's code
\* until each retires at idle. A stale supervisor (swap-stale only) sees its child serve a build it did not spawn and
\* drains it.
Swap == /\ pc = "handover" /\ where # "none" /\ build = "old" /\ oldSwaps
        /\ (~repair \/ Fault = "swap-outside")
        /\ (~stale \/ Fault = "swap-stale")
        /\ (~intr \/ Fault = "interrupt-swaps")
        /\ build' = "new" /\ pc' = "confirm"
        /\ draining' = stale
        /\ adopted' = TRUE
        /\ UNCHANGED <<where, sup, stale, oldSwaps, work, repair, healthy, forked, cut, result, intr, reads, halted,
                       drv>>
        /\ UNCHANGED fixed

\* Whether the server's going leaves a supervisor to end before the job starts the target: one outside the job, the
\* job's from before the swap, the job's of another build (it would start a target it may not read), or any under
\* --interrupt (the operator's override starts the target under a supervisor of its own build).
EndsSup == sup \/ stale \/ intr \/ (~reads /\ Fault # "keep-unreader")

Drain == /\ pc = "handover" /\ where # "none" /\ ~work
         /\ where' = "none" /\ build' = "none" /\ adopted' = FALSE /\ drv' = "none"
         /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
         /\ UNCHANGED <<sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr, reads,
                        halted>> /\ UNCHANGED fixed

Defer == /\ pc = "handover" /\ where # "none" /\ work /\ ~intr
         /\ pc' = "done" /\ result' = "deferred"
         /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, intr,
                        reads, halted, adopted, drv>> /\ UNCHANGED fixed

NoServer == /\ pc = "handover" /\ where = "none"
            /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
            /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result,
                           intr, reads, halted, adopted, drv>> /\ UNCHANGED fixed

\* --interrupt: work that outlasts the drain's grace is stopped, as the operator asked; not install's doing (cut).
Interrupt == /\ pc = "handover" /\ where # "none" /\ work /\ intr
             /\ where' = "none" /\ build' = "none" /\ work' = FALSE /\ adopted' = FALSE /\ drv' = "none"
             /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
             /\ UNCHANGED <<sup, stale, oldSwaps, draining, repair, healthy, forked, cut, result, intr, reads, halted>>
             /\ UNCHANGED fixed

\* The planted bug: the outside supervisor ended while its server serves; its SIGTERM stops the server and its work.
EarlyStop == /\ Fault = "early-stop" /\ pc = "handover" /\ sup /\ where # "none"
             /\ sup' = FALSE /\ where' = "none" /\ build' = "none" /\ work' = FALSE /\ adopted' = FALSE
             /\ drv' = "none" /\ cut' = (cut \/ work)
             /\ pc' = "start"
             /\ UNCHANGED <<stale, oldSwaps, draining, repair, healthy, forked, result, intr, reads, halted>>
             /\ UNCHANGED fixed

\* Every supervisor that would bring the server back up outside the job, or keep a swap from it, ended once the server
\* has gone: nothing it ran ends.
StopSup == /\ pc = "stopsup" /\ where = "none"
           /\ sup' = FALSE /\ stale' = FALSE /\ reads' = TRUE /\ pc' = "start"
           /\ UNCHANGED <<where, build, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr, halted,
                          adopted, drv>> /\ UNCHANGED fixed

\* The job's supervisor starts the target, whose drivers start fresh from it. One of another build that cannot read it
\* finds it damaged, stops it and halts (the studio, 2026-11-30): nothing serves.
Start == /\ pc = "start"
         /\ IF reads \/ Fault = "fork"
               THEN /\ where' = IF Fault = "fork" THEN "outside" ELSE "manager"
                    /\ build' = "new" /\ halted' = halted
               ELSE /\ where' = "none" /\ build' = "none" /\ halted' = TRUE
         /\ forked' = (forked \/ Fault = "fork")
         /\ pc' = "confirm"
         /\ stale' = FALSE /\ draining' = FALSE /\ adopted' = FALSE
         /\ UNCHANGED <<sup, oldSwaps, work, repair, healthy, cut, result, intr, reads,
                        drv>> /\ UNCHANGED fixed

\* The server's driver at Inspect went through the swap: none was up, or it is the same process, or the server swapped to
\* names it as the one it retired at idle (StaleRetire WentThrough). A lost one did not.
DriversThrough == drv = "none" \/ SR!WentThrough(drv = "up", drv = "retired")

Serves == where = "manager" /\ build = "new" /\ healthy /\ ~draining
Passes == Serves /\ DriversThrough

\* What the confirm takes as the drivers gone through: DriversThrough; retired-lost, the code before 2026-12-01, takes
\* only the same process; lost-accepted takes any.
ConfirmDrivers == CASE Fault = "retired-lost"  -> drv \in {"none", "up"}
                    [] Fault = "lost-accepted" -> TRUE
                    [] OTHER                   -> DriversThrough

\* A build that passes goes on to the canary; the planted no-confirm takes the handover's word for both.
Confirm == /\ pc = "confirm"
           /\ IF Fault = "no-confirm"
                 THEN pc' = "done" /\ result' = "ok"
                 ELSE IF Serves /\ ConfirmDrivers
                    THEN pc' = "canary" /\ result' = result
                    ELSE pc' = "rollback" /\ result' = result
           /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, intr,
                          reads, halted, adopted, drv>> /\ UNCHANGED fixed

\* What the canary sees broken: the new build's drivers, started fresh for it. The planted canary-adopted looks at the
\* drivers the server runs, which after a swap are the adopted ones, still of the build before: it sees nothing broken.
SeesBroken == IF Fault = "canary-adopted" THEN breaks /\ ~adopted ELSE breaks

\* Each AI ready before is ready on the new build, or --force keeps it anyway; else the install rolls back. The
\* planted no-canary keeps it unchecked.
Canary == /\ pc = "canary"
          /\ IF ~SeesBroken \/ force \/ Fault = "no-canary"
                THEN pc' = "done" /\ result' = "ok"
                ELSE pc' = "rollback" /\ result' = result
          /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, intr,
                         reads, halted, adopted, drv>> /\ UNCHANGED fixed

\* A swap back: the server under the job, its supervisor keeping a swap, and the build before taking one.
CanSwapBack == where = "manager" /\ ~stale /\ oldSwaps

\* Back to the old build in place: the same process, its work goes on, its drivers adopted again.
RollbackSwap == /\ pc = "rollback" /\ CanSwapBack
                /\ build' = "old" /\ draining' = FALSE /\ adopted' = TRUE
                /\ pc' = "done" /\ result' = "rolledback"
                /\ UNCHANGED <<where, sup, stale, oldSwaps, work, repair, healthy, forked, cut, intr, reads, halted,
                               drv>>
                /\ UNCHANGED fixed

\* The swap back never reaches its swap point before its deadline: given up, the target serves on (it hands over at a
\* quiet point by itself), and install fails saying so.
RollbackStuck == /\ pc = "rollback" /\ CanSwapBack
                 /\ pc' = "done" /\ result' = "failed"
                 /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut,
                                intr, reads, halted, adopted, drv>> /\ UNCHANGED fixed

\* A server that serves and cannot be swapped back is left serving the target: nothing is stopped, install fails loudly.
\* `rollback-stop` hands over anyway: the server is stopped (the drain's start, or a stale supervisor's kill at its
\* deadline) and started on the old build by the job, and its work is cut.
RollbackCannot == /\ pc = "rollback" /\ where # "none" /\ ~CanSwapBack
                  /\ IF Fault = "rollback-stop"
                        THEN /\ where' = "manager" /\ build' = "old" /\ work' = FALSE /\ cut' = (cut \/ work)
                             /\ stale' = FALSE /\ draining' = FALSE /\ result' = "rolledback" /\ adopted' = FALSE
                             /\ drv' = "none"
                        ELSE /\ result' = "failed"
                             /\ UNCHANGED <<where, build, work, cut, stale, draining, adopted, drv>>
                  /\ pc' = "done"
                  /\ UNCHANGED <<sup, oldSwaps, repair, healthy, forked, intr, reads, halted>> /\ UNCHANGED fixed

\* No server serves: the job starts the old build; nothing runs, so nothing is cut.
RollbackStart == /\ pc = "rollback" /\ where = "none"
                 /\ where' = "manager" /\ build' = "old" /\ stale' = FALSE /\ draining' = FALSE /\ adopted' = FALSE
                 /\ pc' = "done" /\ result' = "rolledback"
                 /\ UNCHANGED <<sup, oldSwaps, work, repair, healthy, forked, cut, intr, reads, halted, drv>>
                 /\ UNCHANGED fixed

Rollback == RollbackSwap \/ RollbackStuck \/ RollbackCannot \/ RollbackStart

\* The server swapped to retires the driver it adopted from the build before at its next idle point (Supervisor.tla
\* RetireStale, by the same rule): the server serves the target with the driver carried up by the swap, no work runs,
\* and its harness reports all its work with its AI not holding it. It names the process in its processes answer
\* (Drivers::retiredAtIdle). Nothing runs, so nothing is cut.
RetireAtIdle == /\ where # "none" /\ SR!Retires(build = "new" /\ drv = "up", ~work, retirable, FALSE)
                /\ drv' = "retired"
                /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut,
                               result, intr, reads, halted, adopted>> /\ UNCHANGED fixed

\* The driver up at Inspect ends for another reason while install hands over or confirms (a crash, its harness's exit,
\* one the swap never carried): not install's doing, and not a retirement the server names.
DriverLost == /\ pc \in {"handover", "confirm"} /\ where # "none" /\ drv = "up"
              /\ drv' = "lost"
              /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut,
                             result, intr, reads, halted, adopted>> /\ UNCHANGED fixed

Step == Inspect \/ Swap \/ Drain \/ Defer \/ Interrupt \/ NoServer \/ EarlyStop \/ StopSup \/ Start \/ Confirm
        \/ Canary \/ Rollback

Next == Step \/ WorkStart \/ WorkEnd \/ RetireAtIdle \/ DriverLost

Spec == Init /\ [][Next]_vars /\ WF_vars(Step)

\* Install never starts a server itself: the server is the job's, or the same process after a swap.
NeverForks == ~forked
\* Nothing install does ends work: a server it replaces is swapped with its work, or drains at a quiet point; a
\* rollback only swaps back, or leaves the target serving.
NeverCutsWork == ~cut
\* Installed means serving the new build under the job, confirmed, every driver up at Inspect gone through the swap
\* (lost-accepted takes a lost one).
OkIsConfirmed == result = "ok" => Passes
\* A build that passes the confirm and the canary is installed, or deferred while work runs: a server outside the job
\* is repaired, and a server that serves the target under the job is confirmed (never drained by a supervisor from
\* before the swap), and a driver the target retired at idle is no failed swap (retired-lost: the studio, 2026-12-01);
\* one lost is.
HealthyInstalls == (pc = "done" /\ healthy /\ (~breaks \/ force) /\ drv # "lost") => result \in {"ok", "deferred"}
\* A build whose drivers stop an AI that was ready is never kept, unless --force: the install rolls back, or fails
\* saying so (a rollback that cannot swap back never stops work).
BrokenNeverKept == result = "ok" => (~breaks \/ force)
\* A supervisor that cannot read the target never starts it: nothing halts for an install.
NeverHalts == ~halted
\* install --interrupt never asks a swap: the same process never goes from the build before to the target.
InterruptNeverSwaps == [][(intr /\ where # "none" /\ build = "old" /\ build' = "new") => FALSE]_vars
\* The install ends.
Ends == <>(pc = "done")

=============================================================================
