-------------------------- MODULE CompactionTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real supervisor is a   *)
(* behaviour of Compaction.tla. The trace is written by                    *)
(* tests/server/compaction_walk.cpp (a seeded random walk: the person      *)
(* sends a prompt; the driver streams text, starts and ends compactions,   *)
(* ok or failed, ends the turn or exits; the server stops and starts       *)
(* again) as CompactionTraceData.tla beside this module. Each record names *)
(* the step and what the supervisor made of the session after it: whether *)
(* its driver runs and a turn is open, whether the AI's text is growing    *)
(* (Supervisor::gathering), whether it compacts (Supervisor::compacting),  *)
(* and, from its effects as Drivers::changes stores them, the compaction   *)
(* entries stored, the ok ends and the run of compaction entries at the    *)
(* transcript's tail. TraceMatches holds on every state, and the model's   *)
(* invariants are checked on the trace.                                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, CompactionTraceData

VARIABLES alive, turn, gathering, open, openedIn, epoch, entries, oks, run, starts, ends, turns, exits, restarts, i

Q == INSTANCE Compaction WITH MaxStarts <- TraceStarts, MaxEnds <- TraceEnds, MaxTurns <- TraceTurns,
                              MaxExits <- TraceExits, MaxRestarts <- TraceRestarts, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"     -> Q!Send
      [] r.op = "text"     -> Q!Text
      [] r.op = "start"    -> Q!Start
      [] r.op = "ok"       -> Q!EndOk
      [] r.op = "failed"   -> Q!EndFailed
      [] r.op = "done"     -> Q!Done
      [] r.op = "exit"     -> Q!Exit
      [] r.op = "restart"  -> Q!Restart
      [] OTHER             -> FALSE

\* The model's session is the code's in record r.
Is(r) == /\ alive = r.alive /\ turn = r.turn /\ gathering = r.gathering /\ open = r.open
         /\ entries = r.entries /\ oks = r.oks /\ run = r.run

TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<alive, turn, gathering, open, openedIn, epoch, entries, oks, run, starts, ends, turns, exits, restarts, i>>

TraceInit == Q!Init /\ i = 1

\* The code's session in record r, after the step.
Becomes(r) == /\ alive' = r.alive /\ turn' = r.turn /\ gathering' = r.gathering /\ open' = r.open
              /\ entries' = r.entries /\ oks' = r.oks /\ run' = r.run

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
AtMostOne == Q!AtMostOne
NeverStuck == Q!NeverStuck
OneEntryPerCompaction == Q!OneEntryPerCompaction
OneBubble == Q!OneBubble
=============================================================================
