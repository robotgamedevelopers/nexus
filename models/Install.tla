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
(*   Rollback  only by a swap back, the work going on; a swap back that    *)
(*             never reaches its swap point is given up (Stuck). A server  *)
(*             that cannot be swapped back is left serving the target:     *)
(*             install fails loudly and nothing is stopped                 *)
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
(*   swap-gap-cold  the code before 2026-11-30 21:41: a swap whose answer  *)
(*                  is lost leaves no process watched, the exec is taken   *)
(*                  for a server gone, and the job's supervisor is ended   *)
(*                  with the swapped server running: it kills it, and the  *)
(*                  job starts the target cold (SwapNeverCold)             *)
(*                                                                         *)
(* SwapUnanswered, GapServes, SwapSeen and LiveServes are the exec's gap: *)
(* the server's process runs while its socket is away, and install waits  *)
(* for it rather than end anything (handover.cpp SwapReply::Unanswered,   *)
(* install.cpp serverStillRuns).                                          *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Fault

ASSUME Fault \in {"none", "fork", "early-stop", "swap-outside", "no-confirm", "swap-stale", "rollback-stop",
                  "interrupt-swaps", "keep-unreader", "swap-gap-cold"}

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
          gap,      \* the server execs the target: its process runs, its socket is away until the target serves
          knows,    \* install watches the swapping process through the gap (it holds its pid)
          swapped,  \* ghost: a swap carried the server to the target in place
          cold      \* ghost: after a swap, a server was started cold (every turn cut: the studio, 2026-11-30 21:41)

ext == <<gap, knows, swapped, cold>>

vars == <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr, reads,
          halted, gap, knows, swapped, cold>>

Pcs == {"idle", "handover", "swapgap", "stopsup", "start", "confirm", "rollback", "done"}

TypeOK ==
    /\ pc \in Pcs
    /\ where \in {"manager", "outside", "none"}
    /\ build \in {"old", "new", "none"}
    /\ sup \in BOOLEAN /\ stale \in BOOLEAN /\ oldSwaps \in BOOLEAN /\ draining \in BOOLEAN
    /\ work \in BOOLEAN /\ repair \in BOOLEAN /\ healthy \in BOOLEAN
    /\ forked \in BOOLEAN /\ cut \in BOOLEAN
    /\ result \in {"none", "ok", "rolledback", "deferred", "failed"}
    /\ intr \in BOOLEAN /\ reads \in BOOLEAN /\ halted \in BOOLEAN
    /\ gap \in BOOLEAN /\ knows \in BOOLEAN /\ swapped \in BOOLEAN /\ cold \in BOOLEAN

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
    /\ gap = FALSE /\ knows = FALSE /\ swapped = FALSE /\ cold = FALSE

\* The person's work, whenever a server runs.
WorkStart == /\ where # "none" /\ ~work /\ work' = TRUE
             /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, repair, healthy, forked, cut, result,
                            intr, reads, halted>> /\ UNCHANGED ext
WorkEnd == /\ work /\ work' = FALSE
           /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, repair, healthy, forked, cut, result,
                          intr, reads, halted>> /\ UNCHANGED ext

Inspect == /\ pc = "idle"
           /\ repair' = (where = "outside")
           /\ pc' = "handover"
           /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, healthy, forked, cut, result, intr,
                          reads, halted>> /\ UNCHANGED ext

\* Whether install may ask the server to swap: under the job, a build before that takes one, a supervisor that keeps one.
SwapAsked == /\ pc = "handover" /\ where # "none" /\ build = "old" /\ oldSwaps
             /\ (~repair \/ Fault = "swap-outside")
             /\ (~stale \/ Fault = "swap-stale")
             /\ (~intr \/ Fault = "interrupt-swaps")

\* In place: the same process, its work goes on. A stale supervisor (swap-stale only) sees its child serve a build it
\* did not spawn and drains it. The answer came: the exec's gap is the handover's wait (Handover.tla SrvSwap).
Swap == /\ SwapAsked
        /\ build' = "new" /\ pc' = "confirm"
        /\ draining' = stale
        /\ swapped' = TRUE
        /\ UNCHANGED <<where, sup, stale, oldSwaps, work, repair, healthy, forked, cut, result, intr, reads, halted>>
        /\ UNCHANGED <<gap, knows, cold>>

\* The swap's answer is lost (the server's loop answered after the handover's 4 s wait), and the server takes the swap
\* anyway and execs at once: its process runs, its socket is away. Install watches that process through the gap
\* (handover.cpp SwapReply::Unanswered): the pid it saw before asking. The code before 2026-11-30 forgot it
\* (swap-gap-cold).
SwapUnanswered == /\ SwapAsked
                  /\ gap' = TRUE /\ build' = "new" /\ pc' = "swapgap"
                  /\ knows' = (Fault # "swap-gap-cold")
                  /\ draining' = stale
                  /\ UNCHANGED <<where, sup, stale, oldSwaps, work, repair, healthy, forked, cut, result, intr, reads,
                                 halted, swapped, cold>>

\* The image exec'd serves the target: the drivers and services adopted, the work going on.
GapServes == /\ gap /\ where # "none"
             /\ gap' = FALSE /\ swapped' = TRUE
             /\ UNCHANGED <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut,
                            result, intr, reads, halted, knows, cold>>

\* Install sees the target serve: the swap is done, on to the confirm.
SwapSeen == /\ pc = "swapgap" /\ ~gap /\ where # "none"
            /\ pc' = "confirm"
            /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result,
                           intr, reads, halted>> /\ UNCHANGED ext

\* The bug (swap-gap-cold): the socket away and no process watched, install takes the exec for a server gone and goes on
\* as after a drain: the supervisor to end, or the job's start.
GapGone == /\ pc = "swapgap" /\ gap /\ ~knows
           /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
           /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result,
                          intr, reads, halted>> /\ UNCHANGED ext

\* Whether the server's going leaves a supervisor to end before the job starts the target: one outside the job, the
\* job's from before the swap, the job's of another build (it would start a target it may not read), or any under
\* --interrupt (the operator's override starts the target under a supervisor of its own build).
EndsSup == sup \/ stale \/ intr \/ (~reads /\ Fault # "keep-unreader")

Drain == /\ pc = "handover" /\ where # "none" /\ ~work
         /\ where' = "none" /\ build' = "none"
         /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
         /\ UNCHANGED <<sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr, reads,
                        halted>> /\ UNCHANGED ext

Defer == /\ pc = "handover" /\ where # "none" /\ work /\ ~intr
         /\ pc' = "done" /\ result' = "deferred"
         /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, intr,
                        reads, halted>> /\ UNCHANGED ext

NoServer == /\ pc = "handover" /\ where = "none"
            /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
            /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result,
                           intr, reads, halted>> /\ UNCHANGED ext

\* --interrupt: work that outlasts the drain's grace is stopped, as the operator asked; not install's doing (cut).
Interrupt == /\ pc = "handover" /\ where # "none" /\ work /\ intr
             /\ where' = "none" /\ build' = "none" /\ work' = FALSE
             /\ pc' = IF EndsSup THEN "stopsup" ELSE "start"
             /\ UNCHANGED <<sup, stale, oldSwaps, draining, repair, healthy, forked, cut, result, intr, reads, halted>> /\ UNCHANGED ext

\* The planted bug: the outside supervisor ended while its server serves; its SIGTERM stops the server and its work.
EarlyStop == /\ Fault = "early-stop" /\ pc = "handover" /\ sup /\ where # "none"
             /\ sup' = FALSE /\ where' = "none" /\ build' = "none" /\ work' = FALSE
             /\ cut' = (cut \/ work)
             /\ pc' = "start"
             /\ UNCHANGED <<stale, oldSwaps, draining, repair, healthy, forked, result, intr, reads, halted>> /\ UNCHANGED ext

\* Every supervisor that would bring the server back up outside the job, or keep a swap from it, ended once the server
\* has gone: nothing it ran ends. "Gone" is its process ended, never only its socket away (install.cpp
\* serverStillRuns). The code before 2026-11-30 (swap-gap-cold) ended the job's supervisor with its server's process
\* still running: the supervisor's SIGTERM stopped its child, then SIGKILLed it at 5 s, with its work.
StopSup == /\ pc = "stopsup" /\ (where = "none" \/ Fault = "swap-gap-cold")
           /\ sup' = FALSE /\ stale' = FALSE /\ reads' = TRUE /\ pc' = "start"
           /\ where' = "none" /\ build' = "none" /\ work' = FALSE /\ cut' = (cut \/ work) /\ gap' = FALSE
           /\ UNCHANGED <<oldSwaps, draining, repair, healthy, forked, result, intr, halted, knows, swapped, cold>>

\* The server's process still runs where install would end a supervisor or start the job: it waits (install.cpp
\* ManagedStart, StartReply::Waiting), and a server that comes to serve the target is the swap, seen.
LiveServes == /\ pc \in {"stopsup", "start"} /\ where = "manager" /\ ~gap /\ build = "new"
              /\ pc' = "confirm"
              /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result,
                             intr, reads, halted>> /\ UNCHANGED ext

\* The job's supervisor starts the target. One of another build that cannot read it finds it damaged, stops it and halts
\* (the studio, 2026-11-30): nothing serves.
Start == /\ pc = "start" /\ where = "none"
         /\ IF reads \/ Fault = "fork"
               THEN /\ where' = IF Fault = "fork" THEN "outside" ELSE "manager"
                    /\ build' = "new" /\ halted' = halted
               ELSE /\ where' = "none" /\ build' = "none" /\ halted' = TRUE
         /\ forked' = (forked \/ Fault = "fork")
         /\ pc' = "confirm"
         /\ stale' = FALSE /\ draining' = FALSE
         /\ cold' = (cold \/ swapped)
         /\ UNCHANGED <<sup, oldSwaps, work, repair, healthy, cut, result, intr, reads, gap, knows, swapped>>

Passes == where = "manager" /\ build = "new" /\ healthy /\ ~draining

Confirm == /\ pc = "confirm"
           /\ IF Passes \/ Fault = "no-confirm"
                 THEN pc' = "done" /\ result' = "ok"
                 ELSE pc' = "rollback" /\ result' = result
           /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, intr,
                          reads, halted>> /\ UNCHANGED ext

\* A swap back: the server under the job, its supervisor keeping a swap, and the build before taking one.
CanSwapBack == where = "manager" /\ ~stale /\ oldSwaps

\* Back to the old build in place: the same process, its work goes on.
RollbackSwap == /\ pc = "rollback" /\ CanSwapBack
                /\ build' = "old" /\ draining' = FALSE
                /\ pc' = "done" /\ result' = "rolledback"
                /\ UNCHANGED <<where, sup, stale, oldSwaps, work, repair, healthy, forked, cut, intr, reads, halted>> /\ UNCHANGED ext

\* The swap back never reaches its swap point before its deadline: given up, the target serves on (it hands over at a
\* quiet point by itself), and install fails saying so.
RollbackStuck == /\ pc = "rollback" /\ CanSwapBack
                 /\ pc' = "done" /\ result' = "failed"
                 /\ UNCHANGED <<where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut,
                                intr, reads, halted>> /\ UNCHANGED ext

\* A server that serves and cannot be swapped back is left serving the target: nothing is stopped, install fails loudly.
\* `rollback-stop` hands over anyway: the server is stopped (the drain's start, or a stale supervisor's kill at its
\* deadline) and started on the old build by the job, and its work is cut.
RollbackCannot == /\ pc = "rollback" /\ where # "none" /\ ~CanSwapBack
                  /\ IF Fault = "rollback-stop"
                        THEN /\ where' = "manager" /\ build' = "old" /\ work' = FALSE /\ cut' = (cut \/ work)
                             /\ stale' = FALSE /\ draining' = FALSE /\ result' = "rolledback"
                        ELSE /\ result' = "failed"
                             /\ UNCHANGED <<where, build, work, cut, stale, draining>>
                  /\ pc' = "done"
                  /\ UNCHANGED <<sup, oldSwaps, repair, healthy, forked, intr, reads, halted>> /\ UNCHANGED ext

\* No server serves: the job starts the old build; nothing runs, so nothing is cut.
RollbackStart == /\ pc = "rollback" /\ where = "none"
                 /\ where' = "manager" /\ build' = "old" /\ stale' = FALSE /\ draining' = FALSE
                 /\ pc' = "done" /\ result' = "rolledback"
                 /\ cold' = (cold \/ swapped)
                 /\ UNCHANGED <<sup, oldSwaps, work, repair, healthy, forked, cut, intr, reads, halted, gap, knows,
                                swapped>>

Rollback == RollbackSwap \/ RollbackStuck \/ RollbackCannot \/ RollbackStart

Step == Inspect \/ Swap \/ SwapUnanswered \/ GapServes \/ SwapSeen \/ GapGone \/ LiveServes \/ Drain \/ Defer \/ Interrupt \/ NoServer \/ EarlyStop \/ StopSup \/ Start \/ Confirm
        \/ Rollback

Next == Step \/ WorkStart \/ WorkEnd

Spec == Init /\ [][Next]_vars /\ WF_vars(Step)

\* Install never starts a server itself: the server is the job's, or the same process after a swap.
NeverForks == ~forked
\* Nothing install does ends work: a server it replaces is swapped with its work, or drains at a quiet point; a
\* rollback only swaps back, or leaves the target serving.
NeverCutsWork == ~cut
\* Installed means serving the new build under the job, confirmed.
OkIsConfirmed == result = "ok" => Passes
\* A build that passes the confirm is installed, or deferred while work runs: a server outside the job is repaired,
\* and a server that serves the target under the job is confirmed (never drained by a supervisor from before the swap).
HealthyInstalls == (pc = "done" /\ healthy) => result \in {"ok", "deferred"}
\* A supervisor that cannot read the target never starts it: nothing halts for an install.
NeverHalts == ~halted
\* install --interrupt never asks a swap: the same process never goes from the build before to the target.
InterruptNeverSwaps == [][(intr /\ where # "none" /\ build = "old" /\ build' = "new") => FALSE]_vars
\* A swap that succeeded is never followed by a cold start: once the target served in the same process, no server is
\* started fresh (the studio, 2026-11-30 21:41: a lost swap answer, the supervisor ended, every turn cut).
SwapNeverCold == ~cold
\* The install ends.
Ends == <>(pc = "done")

=============================================================================
