---------------------------- MODULE AsyncRoomSlots ----------------------------
\* A job that needs a descriptor slot (AsyncJobSpec::holds_descriptor) needs two things to run: one of its AI's workers
\* (EngineAsyncJobs.tla) and one of the slots all AIs share (DescriptorSlots.tla). app/engine/async_jobs.cpp gives it
\* the worker first and the slot last, so a slot is only ever held by a job that runs: an AI whose workers are all busy
\* with long calls keeps none from the others, however many more it asks for.
\*
\* Which waiting job a free slot goes to is DescriptorSlots.tla's; here it may be any. The last free slot may be kept from
\* an AI that has one already.
\*
\* Fault (reversed witnesses, each refused):
\*   "slot_first"   a job takes its slot before it has a worker (the code before this model)
\*   "keeps_worker" a job that ends while it waits for a slot keeps its worker
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS Ais, MaxJobs, Workers, Slots, Fault
Jobs == 1..MaxJobs

VARIABLES n,      \* jobs submitted
          ai, needs,  \* whose each is, and whether it needs a slot
          st,     \* "unused", "queued" (for a worker), "waiting" (for a slot), "running", "done"
          worker, slot  \* what it holds
vars == <<n, ai, needs, st, worker, slot>>

TypeOK ==
    /\ n \in 0..MaxJobs /\ ai \in [Jobs -> Ais] /\ needs \in [Jobs -> BOOLEAN]
    /\ st \in [Jobs -> {"unused", "queued", "waiting", "running", "done"}]
    /\ worker \in [Jobs -> BOOLEAN] /\ slot \in [Jobs -> BOOLEAN]

Init ==
    /\ n = 0 /\ ai = [j \in Jobs |-> CHOOSE a \in Ais : TRUE] /\ needs = [j \in Jobs |-> FALSE]
    /\ st = [j \in Jobs |-> "unused"]
    /\ worker = [j \in Jobs |-> FALSE] /\ slot = [j \in Jobs |-> FALSE]

Busy(w, a, A) == Cardinality({j \in Jobs : w[j] /\ A[j] = a})
Held(s) == Cardinality({j \in Jobs : s[j]})

\* The state after an AI's free workers, and the free slots, went to jobs that wait: any end of these steps, one job at
\* a time, workers in order of age.
RECURSIVE Settle(_, _, _, _, _)
Settle(A, N, S, W, L) ==
    LET oldest(a) == {j \in Jobs : S[j] = "queued" /\ A[j] = a /\ \A k \in Jobs : S[k] = "queued" /\ A[k] = a => j <= k}
        takes == {j \in UNION {oldest(a) : a \in Ais} : Busy(W, A[j], A) < Workers}
    IN IF takes # {}
       THEN LET j == CHOOSE x \in takes : TRUE
                direct == ~N[j] \/ L[j]
            IN Settle(A, N, [S EXCEPT ![j] = IF direct THEN "running" ELSE "waiting"], [W EXCEPT ![j] = TRUE], L)
       ELSE {[s |-> S, w |-> W, l |-> L]}

\* No slot is idle while a job waits for one, but the last, which an AI that has one already may not get.
Idle(A, S, L) == \E j \in Jobs : /\ S[j] = "waiting"
                                 /\ \/ Held(L) + 1 < Slots
                                    \/ Held(L) < Slots /\ ~\E k \in Jobs : L[k] /\ A[k] = A[j]
\* Slots go to jobs that wait: G, any of them there is room for, and enough of them.
Grants(A, S, L) == {G \in SUBSET {j \in Jobs : S[j] = "waiting"} :
    /\ Cardinality(G) + Held(L) <= Slots
    /\ ~Idle(A, [j \in Jobs |-> IF j \in G THEN "running" ELSE S[j]], [j \in Jobs |-> L[j] \/ j \in G])}
After(A, N, S, W, L) ==
    UNION {{[s |-> [j \in Jobs |-> IF j \in G THEN "running" ELSE x.s[j]], w |-> x.w,
             l |-> [j \in Jobs |-> x.l[j] \/ j \in G]] : G \in Grants(A, x.s, x.l)} : x \in Settle(A, N, S, W, L)}
Becomes(x) == st' = x.s /\ worker' = x.w /\ slot' = x.l

Submit(a, d) ==
    /\ n < MaxJobs /\ n' = n + 1
    /\ LET j == n + 1
           A == [ai EXCEPT ![j] = a]
           N == [needs EXCEPT ![j] = d]
           early == Fault = "slot_first" /\ d /\ Held(slot) < Slots
       IN /\ ai' = A /\ needs' = N
          /\ \E x \in After(A, N, [st EXCEPT ![j] = "queued"], worker, [slot EXCEPT ![j] = early]) : Becomes(x)

\* A running job's work returns; a job that waits, for either, is cancelled.
End(j) ==
    /\ st[j] \in {"queued", "waiting", "running"}
    /\ LET keeps == Fault = "keeps_worker" /\ st[j] = "waiting" IN
       \E x \in After(ai, needs, [st EXCEPT ![j] = "done"], [worker EXCEPT ![j] = keeps], [slot EXCEPT ![j] = FALSE]) :
          Becomes(x)
    /\ UNCHANGED <<n, ai, needs>>

Next == (\E a \in Ais, d \in BOOLEAN : Submit(a, d)) \/ (\E j \in Jobs : End(j))
Spec == Init /\ [][Next]_vars

\* A slot is held only by a job that runs, so it comes back when that job's own work ends.
SlotsRun == \A j \in Jobs : slot[j] => st[j] = "running"
SlotBound == Held(slot) <= Slots
WorkerBound == \A a \in Ais : Busy(worker, a, ai) <= Workers
\* A worker is held by a job that runs or waits for a slot, and by no other.
WorkersUsed == \A j \in Jobs : worker[j] <=> st[j] \in {"waiting", "running"}
\* A job waits for a worker only while all of its own AI's are held.
OwnWait == \A j \in Jobs : st[j] = "queued" => Busy(worker, ai[j], ai) = Workers
NoIdleSlot == ~Idle(ai, st, slot)
Running == \A j \in Jobs : st[j] = "running" => worker[j] /\ (needs[j] => slot[j])
=============================================================================
