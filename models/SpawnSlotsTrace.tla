--------------------------- MODULE SpawnSlotsTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's      *)
(* keeping of a Muse AI's sub-agent slots                                  *)
(* (drivers/rpc/nexus_rpc/spawn_slots.py SpawnSlots; backends.py           *)
(* muse_slots, muse_owed) is a behaviour of SpawnSlots.tla. The trace is   *)
(* written by drivers/rpc/spawn_slots_walk.py as SpawnSlotsTraceData.tla   *)
(* beside this module. Each record names the step and the state after it;  *)
(* TraceMatches requires the spec's to equal the code's, and a step the    *)
(* spec cannot take is a deadlock. The model's invariants are checked on   *)
(* the trace.                                                              *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - Muse: its slots and holders, the subagent items and the refused       *)
(*   spawn's toolCall item it writes, the toolCall item of a spawn that    *)
(*   failed with its admission conflict, the target_missing answer to a    *)
(*   sub-agent tool call naming a child it no longer knows, and its        *)
(*   answer to each turn/steer;                                            *)
(* - the turns' starts and ends, and a new host (SpawnSlots.restart, as    *)
(*   backends.muse calls it before its sweep).                             *)
(* The driver's state (held, refused, notice, stuck) is read off the real  *)
(* SpawnSlots; said is whether Muse took the free-slot line in that step,  *)
(* and told whether it took the stuck line.                                *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, SpawnSlotsTraceData

VARIABLES held, refused, notice, inTurn, waiting, owed, steps, gone, stuck, seen, lines, i

M == INSTANCE SpawnSlots WITH Kids <- TraceKids, Cap <- TraceCap, MaxSteps <- TraceMaxSteps

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "spawn"   -> M!Spawn(r.kid)
      [] r.op = "refuse"  -> M!Refuse
      [] r.op = "free"    -> M!Free(r.kid, r.said)
      [] r.op = "disown"  -> M!Disown(r.kid)
      [] r.op = "conflict" -> M!Conflict(r.told)
      [] r.op = "start"   -> M!Start(r.said, r.told)
      [] r.op = "finish"  -> M!Finish
      [] r.op = "restart" -> M!Restart
      [] OTHER            -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ held = r.held /\ refused = r.refused /\ notice = r.notice /\ inTurn = r.inTurn /\ steps = r.steps
             /\ stuck = r.stuck

traceVars == <<held, refused, notice, inTurn, waiting, owed, steps, gone, stuck, seen, lines, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
SpawnSlotsSpec == M!SafeSpec
TypeOK == M!TypeOK
Known == M!Known
DisownedNotHeld == M!DisownedNotHeld
SaidOnce == M!SaidOnce
SaidOnSight == M!SaidOnSight
StuckKnown == M!StuckKnown
=============================================================================
