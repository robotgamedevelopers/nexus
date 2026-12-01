------------------------- MODULE CodexProgramsTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's      *)
(* count of a Codex AI's background programs                               *)
(* (drivers/rpc/nexus_rpc/backends.py codex_programs, CodexAgents.calls;   *)
(* driver.py Turn.program) is a behaviour of CodexPrograms.tla. The trace  *)
(* is written by drivers/rpc/codex_programs_walk.py as                     *)
(* CodexProgramsTraceData.tla beside this module. Each record names the    *)
(* step and the state after it; TraceMatches requires the spec's to equal  *)
(* the code's, and a step the spec cannot take is a deadlock. The model's  *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - Codex: the walk writes each command's commandExecution item/started   *)
(*   and item/completed, each thread's next step (a reasoning or           *)
(*   agentMessage item/started) and turn/completed, as Codex 0.167.2 does; *)
(*   phase and yielded are the walk's truth of each command (in its call,  *)
(*   its call returned with it running, ended), and hq its ledger of the   *)
(*   notifications written and not yet read;                               *)
(* - the read: the walk hands each notification to the code in order, as   *)
(*   codex_turn and codex_idle do.                                         *)
(* The driver's state (calls, counted) is read off the real CodexAgents    *)
(* and Turn.programs.                                                      *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, CodexProgramsTraceData

VARIABLES phase, yielded, hq, calls, counted, steps, i

M == INSTANCE CodexPrograms WITH Threads <- TraceThreads, PerThread <- TracePerThread, MaxSteps <- TraceMaxSteps,
                                 MaxQueue <- TraceMaxQueue

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "begin"    -> M!Begin(r.c)
      [] r.op = "end"      -> M!End(r.c)
      [] r.op = "yield"    -> M!Yield(r.c)
      [] r.op = "sampled"  -> M!Step(r.t, "sampled")
      [] r.op = "turnend"  -> M!Step(r.t, "turnend")
      [] r.op = "read"     -> M!Read
      [] OTHER             -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ phase = r.phase /\ yielded = r.yielded /\ hq = r.hq /\ calls = r.calls /\ counted = r.counted
             /\ steps = r.steps

traceVars == <<phase, yielded, hq, calls, counted, steps, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
CodexProgramsSpec == M!SafeSpec
TypeOK == M!TypeOK
ForegroundNeverCounted == M!ForegroundNeverCounted
NoneLeftOver == M!NoneLeftOver
CountsTheBackground == M!CountsTheBackground
=============================================================================
