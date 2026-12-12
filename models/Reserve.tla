---------------------------- MODULE Reserve ----------------------------
(* nexus_reserve's ledger and job-slot lifecycle (tools/reserve/reserve.cpp transition and tools/reserve/run.cpp):
   one Nexus host's slots, held by sessions and project jobs, with dynamic capacity.

   A session holds at most one lease. A lease takes Take slots (the request's `slots`, 1 unless given, never more
   than the host's current capacity `cap`), or with exclusive every slot. Capacity may be lowered under live leases:
   existing leases remain until release or expiry, `Free` clamps at 0, and no new lease is admitted until free slots
   cover the request. A job lease (`job = TRUE`) is owned by a running helper (`proc = "running"`) that renews it,
   enters bounded post-reap pipe drain (`proc = "draining"`), and releases it on exit; if the lease expires while
   running, renewal fails and the helper kills the child; if the helper crashes (`proc = "orphaned"`), the watchdog
   kills the process group and the lease expires.

   Fault (the reversed witnesses, witnesses/WReserve*.cfg):
   - "one-slot": admits a lease when one slot is free, whatever it takes (violates WithinCapacity).
   - "count-holders": says free = cap less the number of holders after a release (violates SaidTrue).
   - "unbounded-drain": allows post-reap pipe drain to stall past lease expiry (violates RunningJobHoldsLiveLease). *)
EXTENDS Naturals, FiniteSets

CONSTANTS Owners, Capacity, Fault

VARIABLES held,   \* [Owners -> 0..Capacity]: the slots each session's lease takes, 0 for none
          excl,   \* [Owners -> BOOLEAN]: the lease is exclusive
          job,    \* [Owners -> BOOLEAN]: the lease is owned by a project job
          proc,   \* [Owners -> {"idle", "running", "draining", "orphaned"}]: project job process state
          cap,    \* 1..Capacity: current configured host capacity
          said    \* what the last answer said was free

vars == <<held, excl, job, proc, cap, said>>

RECURSIVE SumOver(_, _)
SumOver(f, S) == IF S = {} THEN 0 ELSE LET o == CHOOSE x \in S : TRUE IN f[o] + SumOver(f, S \ {o})

Holders(h) == {o \in Owners : h[o] > 0}
Used(h, x, c) == IF \E o \in Owners : x[o] THEN c ELSE SumOver(h, Owners)
Free(h, x, c) == IF c >= Used(h, x, c) THEN c - Used(h, x, c) ELSE 0

Init == /\ held = [o \in Owners |-> 0]
        /\ excl = [o \in Owners |-> FALSE]
        /\ job  = [o \in Owners |-> FALSE]
        /\ proc = [o \in Owners |-> "idle"]
        /\ cap  = Capacity
        /\ said = Capacity

\* A session with no lease takes n slots when n are free (reserve.cpp transition, "acquire").
Acquire(o, n) ==
    /\ held[o] = 0
    /\ n \in 1..cap
    /\ IF Fault = "one-slot" THEN Free(held, excl, cap) >= 1 ELSE Free(held, excl, cap) >= n
    /\ held' = [held EXCEPT ![o] = n]
    /\ UNCHANGED <<excl, job, proc, cap>>
    /\ said' = Free(held', excl, cap)

\* With exclusive, every slot, and only when none is held.
AcquireExclusive(o) ==
    /\ held[o] = 0
    /\ Used(held, excl, cap) = 0
    /\ held' = [held EXCEPT ![o] = cap]
    /\ excl' = [excl EXCEPT ![o] = TRUE]
    /\ UNCHANGED <<job, proc, cap>>
    /\ said' = 0

\* Not enough free: the ledger is unchanged, the answer says busy and what is free.
Busy(o, n) ==
    /\ held[o] = 0
    /\ n \in 1..cap
    /\ Free(held, excl, cap) < n
    /\ UNCHANGED <<held, excl, job, proc, cap>>
    /\ said' = Free(held, excl, cap)

\* A non-job holder renews its live lease.
Renew(o) ==
    /\ held[o] > 0
    /\ ~job[o]
    /\ UNCHANGED <<held, excl, job, proc, cap>>
    /\ said' = Free(held, excl, cap)

\* The non-job holder releases its lease (reserve.cpp "release"), and the answer says what is free.
Release(o) ==
    /\ held[o] > 0
    /\ ~job[o]
    /\ held' = [held EXCEPT ![o] = 0]
    /\ excl' = [excl EXCEPT ![o] = FALSE]
    /\ UNCHANGED <<job, proc, cap>>
    /\ said' = IF Fault = "count-holders"
               THEN IF cap >= Cardinality(Holders(held')) THEN cap - Cardinality(Holders(held')) ELSE 0
               ELSE Free(held', excl', cap)

\* Host capacity is updated (including lowering capacity under live leases).
SetCapacity(c) ==
    /\ c \in 1..Capacity
    /\ c # cap
    /\ cap' = c
    /\ UNCHANGED <<held, excl, job, proc>>
    /\ said' = Free(held, excl, c)

\* A project job acquires n job slots and spawns its sandboxed child + watchdog.
JobStart(o, n) ==
    /\ held[o] = 0
    /\ proc[o] = "idle"
    /\ n \in 1..cap
    /\ IF Fault = "one-slot" THEN Free(held, excl, cap) >= 1 ELSE Free(held, excl, cap) >= n
    /\ held' = [held EXCEPT ![o] = n]
    /\ job'  = [job  EXCEPT ![o] = TRUE]
    /\ proc' = [proc EXCEPT ![o] = "running"]
    /\ UNCHANGED <<excl, cap>>
    /\ said' = Free(held', excl, cap)

\* A project job acquires an exclusive job lease and spawns its sandboxed child + watchdog.
JobStartExclusive(o) ==
    /\ held[o] = 0
    /\ proc[o] = "idle"
    /\ Used(held, excl, cap) = 0
    /\ held' = [held EXCEPT ![o] = cap]
    /\ excl' = [excl EXCEPT ![o] = TRUE]
    /\ job'  = [job  EXCEPT ![o] = TRUE]
    /\ proc' = [proc EXCEPT ![o] = "running"]
    /\ UNCHANGED cap
    /\ said' = 0

\* Running job helper renews its live job lease (run.cpp 15s renew loop).
JobRenew(o) ==
    /\ proc[o] = "running"
    /\ held[o] > 0
    /\ job[o]
    /\ UNCHANGED <<held, excl, job, proc, cap>>
    /\ said' = Free(held, excl, cap)

\* Child exited; helper enters bounded post-reap pipe drain (run.cpp 1s poll drain).
JobEnterDrain(o) ==
    /\ proc[o] = "running"
    /\ held[o] > 0
    /\ job[o]
    /\ proc' = [proc EXCEPT ![o] = "draining"]
    /\ UNCHANGED <<held, excl, job, cap, said>>

\* Bounded drain finishes before lease expiry; helper releases its job lease.
JobFinish(o) ==
    /\ proc[o] = "draining"
    /\ held' = [held EXCEPT ![o] = 0]
    /\ excl' = [excl EXCEPT ![o] = FALSE]
    /\ job'  = [job  EXCEPT ![o] = FALSE]
    /\ proc' = [proc EXCEPT ![o] = "idle"]
    /\ UNCHANGED cap
    /\ said' = Free(held', excl', cap)

\* Lease expired while job was running: helper's renewal fails and helper kills the child process group.
JobLeaseExpired(o) ==
    /\ proc[o] = "running"
    /\ held[o] > 0
    /\ job[o]
    /\ held' = [held EXCEPT ![o] = 0]
    /\ excl' = [excl EXCEPT ![o] = FALSE]
    /\ job'  = [job  EXCEPT ![o] = FALSE]
    /\ proc' = [proc EXCEPT ![o] = "idle"]
    /\ UNCHANGED cap
    /\ said' = Free(held', excl', cap)

\* Helper process is killed (SIGKILL) while running or draining; child becomes orphaned until watchdog kills it.
HelperCrash(o) ==
    /\ proc[o] \in {"running", "draining"}
    /\ proc' = [proc EXCEPT ![o] = "orphaned"]
    /\ UNCHANGED <<held, excl, job, cap, said>>

\* Watchdog detects helper death and kills the orphaned child process group (and removes scratch).
WatchdogKill(o) ==
    /\ proc[o] = "orphaned"
    /\ proc' = [proc EXCEPT ![o] = "idle"]
    /\ UNCHANGED <<held, excl, job, cap, said>>

\* A lease past its time is dropped by the next call of anyone (transition's sweep).
\* Under Fault = "unbounded-drain", a draining job's lease can expire while the helper is blocked in pipe drain.
Expire(o) ==
    /\ held[o] > 0
    /\ \/ ~job[o]
       \/ proc[o] \in {"idle", "orphaned"}
       \/ (Fault = "unbounded-drain" /\ proc[o] = "draining")
    /\ held' = [held EXCEPT ![o] = 0]
    /\ excl' = [excl EXCEPT ![o] = FALSE]
    /\ job'  = [job  EXCEPT ![o] = FALSE]
    /\ UNCHANGED <<proc, cap>>
    /\ said' = Free(held', excl', cap)

Next == \/ \E c \in 1..Capacity : SetCapacity(c)
        \/ \E o \in Owners :
            \/ \E n \in 1..Capacity : Acquire(o, n) \/ Busy(o, n) \/ JobStart(o, n)
            \/ AcquireExclusive(o) \/ JobStartExclusive(o)
            \/ Renew(o) \/ Release(o)
            \/ JobRenew(o) \/ JobEnterDrain(o) \/ JobFinish(o) \/ JobLeaseExpired(o)
            \/ HelperCrash(o) \/ WatchdogKill(o)
            \/ Expire(o)

Spec == Init /\ [][Next]_vars

TypeOK == /\ held \in [Owners -> 0..Capacity]
          /\ excl \in [Owners -> BOOLEAN]
          /\ job  \in [Owners -> BOOLEAN]
          /\ proc \in [Owners -> {"idle", "running", "draining", "orphaned"}]
          /\ cap  \in 1..Capacity
          /\ said \in 0..Capacity

\* The leases never take more slots than the host's maximum capacity.
WithinCapacity == SumOver(held, Owners) <= Capacity

\* An exclusive lease is the only lease.
ExclusiveAlone == \A o \in Owners : excl[o] => \A p \in Owners \ {o} : held[p] = 0

\* Every answer's free count is the truth of the ledger it leaves.
SaidTrue == said = Free(held, excl, cap)

\* Every actively running or draining job holds a live job lease.
RunningJobHoldsLiveLease ==
    \A o \in Owners : proc[o] \in {"running", "draining"} => (held[o] > 0 /\ job[o])
=============================================================================
