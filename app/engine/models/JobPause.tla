------------------------------ MODULE JobPause ------------------------------
(***************************************************************************)
(* A job's deadline and the waits its work declares (app/engine/           *)
(* async_jobs.h, JobPause; AsyncJobCoordinator::check_deadlines). The work *)
(* sets a flag when it begins to wait; when it ends it adds the time it    *)
(* waited to a total, then clears the flag. The coordinator, on another    *)
(* thread, takes the time, reads the flag, then the total. A job is timed  *)
(* out only for time of its own.                                           *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Limit, MaxClock, Fault

\* clear_first: the flag is cleared before the time is added. no_flag: the coordinator reads the total alone.
ASSUME Fault \in {"none", "clear_first", "no_flag"}

VARIABLES clock, own,          \* the time; how much of it was the work's own (all but its waits)
          flag, total, since,  \* what the work shares, and when its wait began
          work,                \* working, waiting, half (between its two writes)
          look, at, ownAt,     \* the coordinator's look: idle, timed, unflagged; the time it took, and own then
          dead

vars == <<clock, own, flag, total, since, work, look, at, ownAt, dead>>

Init ==
    /\ clock = 0 /\ own = 0
    /\ flag = FALSE /\ total = 0 /\ since = 0
    /\ work = "working"
    /\ look = "idle" /\ at = 0 /\ ownAt = 0
    /\ dead = FALSE

Tick ==
    /\ clock < MaxClock
    /\ clock' = clock + 1
    /\ own' = IF work = "waiting" THEN own ELSE own + 1
    /\ UNCHANGED <<flag, total, since, work, look, at, ownAt, dead>>

Begin ==
    /\ work = "working"
    /\ flag' = TRUE /\ since' = clock /\ work' = "waiting"
    /\ UNCHANGED <<clock, own, total, look, at, ownAt, dead>>

\* The two writes that end a wait.
EndFirst ==
    /\ work = "waiting"
    /\ work' = "half"
    /\ IF Fault = "clear_first" THEN flag' = FALSE /\ UNCHANGED total
                                ELSE total' = total + (clock - since) /\ UNCHANGED flag
    /\ since' = IF Fault = "clear_first" THEN clock - since ELSE since
    /\ UNCHANGED <<clock, own, look, at, ownAt, dead>>
EndSecond ==
    /\ work = "half"
    /\ work' = "working"
    /\ IF Fault = "clear_first" THEN total' = total + since /\ UNCHANGED flag
                                ELSE flag' = FALSE /\ UNCHANGED total
    /\ UNCHANGED <<clock, own, since, look, at, ownAt, dead>>

TakeTime ==
    /\ look = "idle" /\ ~dead
    /\ look' = "timed" /\ at' = clock /\ ownAt' = own
    /\ UNCHANGED <<clock, own, flag, total, since, work, dead>>
ReadFlag ==
    /\ look = "timed"
    /\ look' = IF flag /\ Fault # "no_flag" THEN "idle" ELSE "unflagged"
    /\ UNCHANGED <<clock, own, flag, total, since, work, at, ownAt, dead>>
ReadTotal ==
    /\ look = "unflagged"
    /\ look' = "idle"
    /\ dead' = (at >= Limit + total)
    /\ UNCHANGED <<clock, own, flag, total, since, work, at, ownAt>>

Next == Tick \/ Begin \/ EndFirst \/ EndSecond \/ TakeTime \/ ReadFlag \/ ReadTotal
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ clock \in 0..MaxClock /\ own \in 0..MaxClock /\ total \in 0..MaxClock
    /\ flag \in BOOLEAN /\ dead \in BOOLEAN
    /\ work \in {"working", "waiting", "half"}
    /\ look \in {"idle", "timed", "unflagged"}

\* Timed out only when its own time was up at the moment the coordinator looked at the clock.
OnlyItsOwnTime == dead => ownAt >= Limit
\* The wait it is told of is never longer than the time that passed beside its own.
NeverMoreThanItWaited == total + own <= clock
=============================================================================
