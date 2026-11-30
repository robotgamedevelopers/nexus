------------------------ MODULE ClaudeChildAgentsTrace ------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real Claude driver's   *)
(* child-agent count (drivers/claude/src/driver.ts, Driver.children and    *)
(* take) is a behaviour of ClaudeChildAgents.tla. The trace is written by  *)
(* drivers/claude/test/agents-walk.ts (a seeded random walk over Claude    *)
(* Code's task messages, the driver's own path to a new harness, and the  *)
(* server reading its lines) as ClaudeChildAgentsTraceData.tla beside this *)
(* module. Each record names the step, with its arguments, and the         *)
(* driver's counted tasks, its count and what it wrote after it.           *)
(* TraceMatches requires the spec's driver state and writes to equal the  *)
(* code's; a step the spec cannot take is a deadlock. The model's          *)
(* properties are checked on the trace.                                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, ClaudeChildAgentsTraceData

VARIABLES turn, live, bg, run, work, late, known, reported, wrote, dq, sCount, up, i

D == INSTANCE ClaudeChildAgents WITH Agents <- TraceAgents, Others <- TraceOthers, MaxRun <- TraceMaxRun,
                                     MaxWork <- TraceMaxWork, MaxLate <- TraceMaxLate

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "begin"      -> D!Begin
      [] r.op = "turn-end"   -> D!TurnEnd
      [] r.op = "interrupt"  -> D!InterruptWith(FALSE)
      [] r.op = "spawn"      -> D!SpawnWith(r.t, r.b, FALSE)
      [] r.op = "resume"     -> D!ResumeWith(r.t, FALSE)
      [] r.op = "background" -> D!Background(r.t)
      [] r.op = "finish"     -> D!FinishWith(r.t, FALSE)
      [] r.op = "late"       -> D!LateWith(r.t, FALSE)
      [] r.op = "relaunch"   -> D!RelaunchWith(TRUE)
      [] r.op = "serve"      -> D!Serve
      [] OTHER               -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => LET r == Trace[i - 1] IN known = r.known /\ reported = r.reported /\ wrote = r.wrote

traceVars == <<turn, live, bg, run, work, late, known, reported, wrote, dq, sCount, up, i>>

TraceInit == D!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its properties, checked on the trace.
ClaudeChildAgentsSpec == D!SafeSpec
TypeOK == D!TypeOK
DriverExact == D!DriverExact
ReportedHeld == D!ReportedHeld
ShownExact == D!ShownExact
=============================================================================
