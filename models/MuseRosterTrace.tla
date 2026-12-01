--------------------------- MODULE MuseRosterTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's      *)
(* handling of a Muse AI's sub-agent roster across host restarts           *)
(* (drivers/rpc/nexus_rpc/backends.py: muse_sweep, muse_recovered,         *)
(* muse_close, MUSE_ENDED) is a behaviour of MuseRoster.tla. The trace is  *)
(* written by drivers/rpc/muse_roster_walk.py as MuseRosterTraceData.tla   *)
(* beside this module. Each record names the step and the state after it; *)
(* TraceMatches requires the spec's to equal the code's, and a step the    *)
(* spec cannot take is a deadlock. The model's invariants are checked on   *)
(* the trace.                                                              *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - Muse: FakeMuse in the walk's process holds the roster, the bound      *)
(*   children and the runtimes (roster, bound, alive, host), keeps the     *)
(*   root's slots as Muse 1.4.25 does, and answers subagent/list and       *)
(*   subagent/close as its MSP schema says; its recovery scan folds a      *)
(*   bound row at the walk's choice, between the driver's calls too;       *)
(* - the AI and the host: the walk spawns (bound or deferred), ends and    *)
(*   cancels children, and stops and starts the host;                      *)
(* - the driver's place: phase is the walk's (sweep from the code's        *)
(*   subagent/list until muse_sweep returns), and listed is the rows of    *)
(*   the code's list answer that the code's own MUSE_ENDED leaves open,    *)
(*   less those it has closed.                                             *)
(* Which rows the driver closes, and when, is the code's: each close is a  *)
(* call the real muse_sweep or muse_recovered makes.                       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, MuseRosterTraceData

VARIABLES roster, bound, alive, host, phase, listed, restarts, i

M == INSTANCE MuseRoster WITH Kids <- TraceKids, Cap <- TraceCap, MaxRestarts <- TraceMaxRestarts

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "spawn"         -> M!Spawn(r.k, r.b)
      [] r.op = "reject"        -> M!Reject
      [] r.op = "finish"        -> M!Finish(r.k)
      [] r.op = "cancel"        -> M!Cancel(r.k)
      [] r.op = "crash"         -> M!Crash
      [] r.op = "start"         -> M!Start
      [] r.op = "fold"          -> M!Fold(r.k)
      [] r.op = "sweep-close"   -> M!SweepClose(r.k)
      [] r.op = "sweep-done"    -> M!SweepDone
      [] r.op = "notice-close"  -> M!NoticeClose(r.k)
      [] OTHER                  -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ roster = r.roster /\ bound = r.bound /\ alive = r.alive /\ host = r.host /\ phase = r.phase
             /\ listed = r.listed /\ restarts = r.restarts

traceVars == <<roster, bound, alive, host, phase, listed, restarts, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
MuseRosterSpec == M!SafeSpec
TypeOK == M!TypeOK
SlotsAreLive == M!SlotsAreLive
StatusResolves == M!StatusResolves
AliveIsLive == M!AliveIsLive
CapacityKept == M!CapacityKept
=============================================================================
