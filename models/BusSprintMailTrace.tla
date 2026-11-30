------------------------- MODULE BusSprintMailTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a run of the server's own decisions   *)
(* on mail for one AI (src/server/bus_sprint.h busAdmit and SprintDesk),   *)
(* driven by tests/server/bus_sprint_walk as BusInbox::receive drives them *)
(* (the store's turns, the retained files, the bus's order and its         *)
(* acknowledgements kept around them, a fake sprint helper whose takes end *)
(* when the walk says, restarts as new desks), is a behaviour of           *)
(* BusSprintMail.tla. The walk writes BusSprintMailTraceData.tla: TraceN,  *)
(* TraceRestarts, and Trace, the state after each event that changed it.  *)
(* counted, the desk's memory of the message whose nags it counted last,   *)
(* is not written: the spec's steps settle it.                             *)
(*                                                                         *)
(* Each record after the first must be one step of BusSprintMail's Next    *)
(* from the one before. Deadlock checking stays on: a step the spec cannot *)
(* take (a nag shown, a deal shown while its take runs, an unlisted sender *)
(* shown, a failed take acknowledged with nothing shown) is a deadlock.    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, BusSprintMailTraceData

VARIABLES mail, queue, ready, acked, store, shown, retained, desk, took, nags, counted, restarts, l

R == INSTANCE BusSprintMail WITH N <- TraceN, MaxRestarts <- TraceRestarts

traceVars == <<mail, queue, ready, acked, store, shown, retained, desk, took, nags, counted, restarts, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ mail = s.mail /\ queue = s.queue /\ ready = s.ready /\ acked = s.acked /\ store = s.store
    /\ shown = s.shown /\ retained = s.retained /\ desk = s.desk /\ took = s.took /\ nags = s.nags
    /\ restarts = s.restarts

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ mail' = s.mail /\ queue' = s.queue /\ ready' = s.ready /\ acked' = s.acked /\ store' = s.store
    /\ shown' = s.shown /\ retained' = s.retained /\ desk' = s.desk /\ took' = s.took /\ nags' = s.nags
    /\ restarts' = s.restarts

TraceInit == l = 1 /\ R!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ R!Next
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
OnlyRosterOrSprintShown == R!OnlyRosterOrSprintShown
NagsNeverShownOrKept == R!NagsNeverShownOrKept
DealShownAfterTake == R!DealShownAfterTake
AckedIsHandled == R!AckedIsHandled
\* The walk ends with every message acknowledged.
Ends == l = Len(Trace) => queue = <<>>
=============================================================================
