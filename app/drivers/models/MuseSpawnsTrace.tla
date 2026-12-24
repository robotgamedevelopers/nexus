--------------------------- MODULE MuseSpawnsTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the C++ Muse adapter's     *)
(* spawn calls (app/drivers/adapters.cpp, Muse's items, with              *)
(* app/drivers/muse_spawns.h MuseSpawns) is a behaviour of MuseSpawns.tla. *)
(* The trace is written by app/drivers/tests/muse_spawns_walk.cpp as       *)
(* MuseSpawnsTraceData.tla, which this module extends. Each record names   *)
(* the step and the code's state after it; TraceMatches requires the       *)
(* spec's to equal the code's, and a step the spec cannot take is a        *)
(* deadlock. The model's invariants are checked on the trace.              *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - Muse: its notifications (the spawn calls' items, the children's       *)
(*   items, turn/completed), as JSON lines the walk writes and feeds to    *)
(*   HarnessAdapter::feed_vendor_line in order (op "read");                *)
(* - the session manager: the turn it opens (op "send") and the stuck line *)
(*   it writes into it (op "tell": muse_stuck_sent), and Muse's answer to   *)
(*   that steer, a line fed as the others (ops "took" and "refused");      *)
(* - the host's end: the walk drops the adapter and makes a new one, as    *)
(*   the session manager does when a driver exits (op "restart").         *)
(* reported is the count of the last ChildAgents line the adapter wrote.   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, MuseSpawnsTraceData

VARIABLES turns, inTurn, hosts, steps, calls, maker, life, hq, open, known, waiting, stalled, spawns, tied, owing,
          named, reported, stuck, tried, blamed, seen, lines, i

M == INSTANCE MuseSpawns WITH Agents <- TraceAgents, Calls <- TraceCalls, Tasks <- TraceTasks,
                              MaxTurn <- TraceMaxTurn, MaxHosts <- TraceMaxHosts, MaxSteps <- TraceMaxSteps,
                              Ties <- "count", Once <- TRUE, Seen <- TRUE,
                              Taken <- TRUE

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"    -> M!Send
      [] r.op = "call"    -> M!CallStart(r.c, r.t)
      [] r.op = "item"    -> M!StartAs(r.a, r.c, r.w)
      [] r.op = "callend" -> M!CallEnd(r.c, r.ok, r.conflict)
      [] r.op = "run"     -> M!Run(r.a)
      [] r.op = "same"    -> M!Same(r.a)
      [] r.op = "end"     -> M!End(r.a)
      [] r.op = "done"    -> M!ParentDone
      [] r.op = "read"    -> M!Read
      [] r.op = "tell"    -> M!Tell
      [] r.op = "took"    -> M!Took
      [] r.op = "refused" -> M!Refused
      [] r.op = "restart" -> M!Restart
      [] OTHER            -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ open = r.open /\ known = r.known /\ waiting = r.waiting /\ stalled = r.stalled
             /\ spawns = r.spawns /\ tied = r.tied /\ named = r.named
             /\ {[task |-> t, n |-> owing[t]] : t \in {x \in TraceTasks : owing[x] # 0}} = r.owing
             /\ reported = r.reported /\ stuck = r.stuck /\ tried = r.tried

traceVars == <<turns, inTurn, hosts, steps, calls, maker, life, hq, open, known, waiting, stalled, spawns, tied,
               owing, named, reported, stuck, tried, blamed, seen, lines, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec and its invariants, checked on the trace.
MuseSpawnsSpec == M!Spec
TypeOK == M!TypeOK
CountIsLive == M!CountIsLive
StalledWaits == M!StalledWaits
OwnChildOnly == M!OwnChildOnly
StalledNeverRuns == M!StalledNeverRuns
SaidOnce == M!SaidOnce
SaidOnSight == M!SaidOnSight
StuckKnown == M!StuckKnown
=============================================================================
