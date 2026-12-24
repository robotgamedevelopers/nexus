-------------------------- MODULE MuseApprovalsTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the C++ Muse approvals     *)
(* (agent_requests::MuseApprovals inside a Muse HarnessAdapter, fed lines  *)
(* and ticked as the session manager feeds and ticks it) is a behaviour of *)
(* MuseApprovals.tla, as shipped (Faults = {}). The trace is written by    *)
(* app/drivers/tests/muse_approvals_walk.cpp as MuseApprovalsTraceData.tla.*)
(* Each record names the step and the code's ledger after it; TraceMatches *)
(* requires the spec's to equal the code's, and a step the spec cannot     *)
(* take is a deadlock. The model's invariants are checked on the trace.    *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run: Muse.  *)
(* The walk opens approvals, says them (approval/request, the              *)
(* approval/requested event) or not, takes or refuses each decide the      *)
(* adapter sends, answers its sweeps with the pending rows in TraceOrder,  *)
(* and resolves closed approvals; and it moves the clock.                  *)
(***************************************************************************)
EXTENDS Naturals, Integers, Sequences, TLC, MuseApprovalsTraceData

VARIABLES w, now, open, waitFrom, asked, viewed, listing, owed, i

M == INSTANCE MuseApprovals WITH Approvals <- TraceApprovals, Order <- TraceOrder, Stages <- TraceStages,
                                 Cap <- TraceCap, QuietMs <- TraceQuiet, SweepMs <- TraceSweep,
                                 MaxStep <- TraceMaxStep, MaxTime <- TraceMaxTime, MaxN <- TraceMaxN, Faults <- {}

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "open"     -> M!Open(r.a)
      [] r.op = "ask"      -> M!Ask(r.a)
      [] r.op = "view"     -> M!View(r.a)
      [] r.op = "resolved" -> M!Resolved(r.a)
      [] r.op = "accept"   -> \E m \in w.inflight : m.id = r.k /\ M!Accept(m)
      [] r.op = "refuse"   -> \E m \in w.inflight : m.id = r.k /\ M!Refuse(m)
      [] r.op = "tick"     -> M!Tick(r.k)
      [] r.op = "listing"  -> \E l \in listing : l.id = r.k /\ M!AnswerListing(l)
      [] OTHER             -> FALSE

\* The code's ledger after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ w.decided = r.decided /\ w.deciding = r.deciding /\ w.n = r.n /\ w.sweeps = r.sweeps
             /\ w.lastSweep = r.lastSweep /\ w.lastLine = r.lastLine

traceVars == <<w, now, open, waitFrom, asked, viewed, listing, owed, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

MuseApprovalsSpec == M!Spec
TypeOK == M!TypeOK
CapRespected == M!CapRespected
NoRepeat == M!NoRepeat
BoundedWait == M!BoundedWait
=============================================================================
