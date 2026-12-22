--------------------------- MODULE Nightly ---------------------------
EXTENDS Naturals, NightlyTrace

\* One runner, one window. Each pending job is a distinct row of the Go
\* tier trace (changed, unfinished, rank). Equal ranks may run either way.
\* An observation and its directive are atomic. External cancellation
\* latency and runner allocation are outside this decision model.
CONSTANT Fault
VARIABLES pending, phase, closed, last
vars == <<pending, phase, closed, last>>

Init ==
    /\ pending = Tiers
    /\ phase = "idle"
    /\ closed = FALSE
    /\ last = "wait"

Priority(j) == IF j[1] THEN 0 ELSE IF j[2] THEN 1 ELSE 2
First(j) == \A k \in pending : j[3] <= k[3]
Dispatch ==
    /\ \E j \in pending :
        /\ IF Fault = "reverse" THEN \A k \in pending : j[3] >= k[3]
                                ELSE First(j)
        /\ pending' = pending \ {j}
    /\ phase' = "queued"

\* The environment can leave the request queued, begin it, or report
\* completion. The next poll can see cutoff at any of these points.
Wait ==
    /\ UNCHANGED pending
    /\ phase' \in CASE phase = "queued"  -> {"queued", "running"}
                    [] phase = "running" -> {"running", "idle"}
                    [] OTHER             -> {"idle"}

Choose(inWindow, active, work) ==
    CASE Fault = "late" /\ ~inWindow /\ ~active /\ work -> "start"
      [] Fault = "rent" /\ inWindow /\ active /\ work -> "rent"
      [] Fault = phase /\ ~inWindow -> "wait"
      [] OTHER -> (CHOOSE d \in Decisions :
          d[1] = inWindow /\ d[2] = active /\ d[3] = work)[4]

Next ==
    \E cutoff \in BOOLEAN :
        /\ closed => cutoff
        /\ closed' = cutoff
        /\ last' = Choose(~cutoff, phase # "idle", pending # {})
        /\ CASE last' = "start" -> Dispatch
             [] last' = "stop"  -> phase' = "idle" /\ UNCHANGED pending
             [] OTHER           -> Wait

Spec == Init /\ [][Next]_vars

\* Independent of Go's ranks. A dispatched job must have had no higher
\* priority job waiting, even when both changed and unfinished are true.
Ordered == \A j \in Tiers \ pending : \A k \in pending : Priority(j) <= Priority(k)
Inside == closed => last # "start"
Cutoff == closed => phase = "idle"
NoRental == last \in {"wait", "start", "stop"}
\* A controller that only waits satisfies the safety properties. Also
\* require dispatch whenever the runner is free and work remains.
Policy ==
    /\ \A j \in Tiers : j[3] = Priority(j)
    /\ \A d \in Decisions :
        d[4] = CASE ~d[1] /\ d[2] -> "stop"
                 [] d[1] /\ ~d[2] /\ d[3] -> "start"
                 [] OTHER -> "wait"
=======================================================================
