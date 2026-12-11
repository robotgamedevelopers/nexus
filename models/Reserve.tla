---------------------------- MODULE Reserve ----------------------------
(* nexus_reserve's ledger (tools/reserve/reserve.cpp transition): one Nexus host's slots, held by sessions.

   A session holds at most one lease. A lease takes Take slots (the request's `slots`, 1 unless given, never more
   than the host's capacity), or with exclusive every slot. A lease ends by release or expiry. Every answer says how
   many slots are free (`available`), and it must be true of the ledger the answer leaves.

   Fault (the reversed witnesses, witnesses/WReserve*.cfg): "one-slot" admits a lease when one slot is free, whatever
   it takes (the check before slots were the number to take); "count-holders" says free = capacity less the number
   of holders after a release (the answer the code gave before), which a lease of several slots or an exclusive one
   makes false. *)
EXTENDS Naturals, FiniteSets

CONSTANTS Owners, Capacity, Fault

VARIABLES held,   \* [Owners -> 0..Capacity]: the slots each session's lease takes, 0 for none
          excl,   \* [Owners -> BOOLEAN]: the lease is exclusive
          said    \* what the last answer said was free

vars == <<held, excl, said>>

RECURSIVE SumOver(_, _)
SumOver(f, S) == IF S = {} THEN 0 ELSE LET o == CHOOSE x \in S : TRUE IN f[o] + SumOver(f, S \ {o})

Holders(h) == {o \in Owners : h[o] > 0}
Used(h, x) == IF \E o \in Owners : x[o] THEN Capacity ELSE SumOver(h, Owners)
Free(h, x) == IF Capacity >= Used(h, x) THEN Capacity - Used(h, x) ELSE 0

Init == held = [o \in Owners |-> 0] /\ excl = [o \in Owners |-> FALSE] /\ said = Capacity

\* A session with no lease takes n slots when n are free (main.go transition, "acquire"; run takes the same way).
Acquire(o, n) ==
    /\ held[o] = 0
    /\ IF Fault = "one-slot" THEN Free(held, excl) >= 1 ELSE Free(held, excl) >= n
    /\ held' = [held EXCEPT ![o] = n]
    /\ UNCHANGED excl
    /\ said' = Free(held', excl)

\* With exclusive, every slot, and only when none is held.
AcquireExclusive(o) ==
    /\ held[o] = 0
    /\ Used(held, excl) = 0
    /\ held' = [held EXCEPT ![o] = Capacity]
    /\ excl' = [excl EXCEPT ![o] = TRUE]
    /\ said' = 0

\* Not enough free: the ledger is unchanged, the answer says busy and what is free.
Busy(o, n) ==
    /\ held[o] = 0
    /\ Free(held, excl) < n
    /\ UNCHANGED <<held, excl>>
    /\ said' = Free(held, excl)

\* The holder releases its lease (main.go "release"), and the answer says what is free.
Release(o) ==
    /\ held[o] > 0
    /\ held' = [held EXCEPT ![o] = 0]
    /\ excl' = [excl EXCEPT ![o] = FALSE]
    /\ said' = IF Fault = "count-holders" THEN Capacity - Cardinality(Holders(held'))
               ELSE Free(held', excl')

\* A lease past its time is dropped by the next call of anyone (transition's sweep); no answer is given here.
Expire(o) ==
    /\ held[o] > 0
    /\ held' = [held EXCEPT ![o] = 0]
    /\ excl' = [excl EXCEPT ![o] = FALSE]
    /\ said' = Free(held', excl')

Next == \E o \in Owners :
            \/ \E n \in 1..Capacity : Acquire(o, n) \/ Busy(o, n)
            \/ AcquireExclusive(o)
            \/ Release(o)
            \/ Expire(o)

Spec == Init /\ [][Next]_vars

TypeOK == /\ held \in [Owners -> 0..Capacity]
          /\ excl \in [Owners -> BOOLEAN]
          /\ said \in 0..Capacity

\* The leases never take more slots than the host has.
WithinCapacity == SumOver(held, Owners) <= Capacity

\* An exclusive lease is the only lease.
ExclusiveAlone == \A o \in Owners : excl[o] => \A p \in Owners \ {o} : held[p] = 0

\* Every answer's free count is the truth of the ledger it leaves.
SaidTrue == said = Free(held, excl)
=============================================================================
