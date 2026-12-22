------------------------ MODULE ClaudeChildAgentsTrace ------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real Claude driver's   *)
(* background work (drivers/claude/src/driver.ts: Driver.children, take,   *)
(* syncBusy, stopOwn) is a behaviour of ClaudeChildAgents.tla. The trace   *)
(* is written by drivers/claude/test/agents-walk.ts (a seeded random walk  *)
(* over Claude Code's task, request and result messages, the server's      *)
(* sends and stops, the driver's own path to a new harness, and the server *)
(* reading its lines) as ClaudeChildAgentsTraceData.tla beside this        *)
(* module. Each record names the step, with its arguments, and the         *)
(* driver's counted tasks, whether it holds a result queued, its count,    *)
(* its busy and the lines it wrote after it. TraceMatches requires the     *)
(* spec's driver state and writes to equal the code's; a step the spec     *)
(* cannot take is a deadlock. The model's properties are checked on the    *)
(* trace.                                                                  *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, ClaudeChildAgentsTraceData

VARIABLES turn, nexus, prompt, pend, live, bg, run, work, late, known, queued, reported, dbusy, wrote, dq, sCount, sBusy,
          sOpen, up, inner, kin, i

\* The walk runs no workflow (its agents are checked by the driver's unit test, test/unit/driver.test.ts).
D == INSTANCE ClaudeChildAgents WITH Agents <- TraceAgents, Shells <- TraceShells, Ambient <- TraceAmbient,
                                     MaxRun <- TraceMaxRun, MaxWork <- TraceMaxWork, MaxLate <- TraceMaxLate,
                                     Workflows <- {}, MaxInner <- 0

ASSUME Len(Trace) >= 1

G == D!Good

Step(r) ==
    CASE r.op = "send"       -> D!SendWith(G)
      [] r.op = "begin"      -> D!BeginWith(G)
      [] r.op = "request"    -> D!RequestWith(G)
      [] r.op = "turn-end"   -> D!TurnEndWith(G)
      [] r.op = "interrupt"  -> D!InterruptWith(G)
      [] r.op = "stop-idle"  -> D!StopIdleWith(TRUE, G)
      [] r.op = "relaunch"   -> D!RelaunchWith(G)
      [] r.op = "spawn"      -> D!SpawnWith(r.t, r.b, G)
      [] r.op = "resume"     -> D!ResumeWith(r.t, r.b, G)
      [] r.op = "background" -> D!BackgroundWith(r.t, G)
      [] r.op = "finish"     -> D!FinishWith(r.t, r.b, G)
      [] r.op = "late"       -> D!LateWith(r.t, G)
      [] r.op = "serve"      -> D!Serve
      [] OTHER               -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => LET r == Trace[i - 1] IN
    known = r.known /\ queued = r.queued /\ reported = r.reported /\ dbusy = r.busy /\ wrote = r.wrote

traceVars == <<turn, nexus, prompt, pend, live, bg, run, work, late, known, queued, reported, dbusy, wrote, dq, sCount,
               sBusy, sOpen, up, inner, kin, i>>

TraceInit == D!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its properties, checked on the trace.
ClaudeChildAgentsSpec == D!SafeSpec
TypeOK == D!TypeOK
DriverExact == D!DriverExact
QueuedExact == D!QueuedExact
ReportedHeld == D!ReportedHeld
ShownExact == D!ShownExact
OpenShown == D!OpenShown
BusyShown == D!BusyShown
GreyMeansStopped == D!GreyMeansStopped
=============================================================================
