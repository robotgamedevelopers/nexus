---------------------------- MODULE TurnStopTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's turn, *)
(* steering and stop (drivers/rpc/nexus_rpc: serve, Turn.run, Turn.steering, *)
(* push_steers, steer_answer, steered_end, reap, and Codex's or             *)
(* Antigravity's backend, TraceQueues for the latter) is a                 *)
(* behaviour of TurnStop.tla with no fault. The trace is written by         *)
(* drivers/rpc/turn_walk.py (a seeded random walk over a fake Codex app     *)
(* server, the server's rules for a turn, a steer and a stop, and the       *)
(* person) as TurnStopTraceData.tla beside this module. Each record names   *)
(* the step and the state after it: the server's turn, the person's stop on *)
(* its way, the driver's turn, the harness, its tool command, the queue,    *)
(* its sub-agents, and the messages waiting in the driver, written into the *)
(* harness's turn unanswered, and refused. TraceMatches requires the spec's *)
(* to equal the code's; a step the spec cannot take is a deadlock. The      *)
(* model's invariants are checked on the trace.                            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, TurnStopTraceData

VARIABLES turn, asked, driver, harness, tool, queue, cut, inbox, flight, refused, running, generating, agents, lost, written,
          delivered, requeued, discarded, missed, i

T == INSTANCE TurnStop WITH MaxQueue <- TraceMaxQueue, Fault <- "none", Queues <- TraceQueues

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "start"      -> T!Start
      [] r.op = "queue"      -> T!Queue
      [] r.op = "tool"       -> T!RunTool
      [] r.op = "tool-ends"  -> T!ToolEnds
      [] r.op = "spawn"      -> T!Spawn
      [] r.op = "agent-ends" -> T!AgentEnds
      [] r.op = "park"       -> T!Park
      [] r.op = "steer"      -> T!Steer
      [] r.op = "accept"     -> T!Accept
      [] r.op = "answer"     -> T!Answer
      [] r.op = "refuse"     -> T!Refuse
      [] r.op = "complete"   -> T!Complete
      [] r.op = "finish"     -> T!Finish
      [] r.op = "press"      -> T!Press
      [] r.op = "arrive"     -> T!Arrive
      [] r.op = "cancel"     -> T!Cancel
      [] r.op = "reap"       -> T!Reap
      [] OTHER               -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ turn = r.turn /\ asked = r.asked /\ driver = r.driver /\ harness = r.harness /\ tool = r.tool
             /\ queue = r.queue /\ agents = r.agents /\ inbox = r.inbox /\ flight = r.flight /\ refused = r.refused
             /\ running = r.running /\ generating = r.generating

traceVars == <<turn, asked, driver, harness, tool, queue, cut, inbox, flight, refused, running, generating, agents, lost, written,
               delivered, requeued, discarded, missed, i>>

TraceInit == T!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its properties, checked on the trace.
TurnStopSpec == T!SafeSpec
TypeOK == T!TypeOK
StopEndsTools == T!StopEndsTools
StopIsClean == T!StopIsClean
NotHeldAtBoundary == T!NotHeldAtBoundary
DeliveredOnce == T!DeliveredOnce
KeepsAgents == T!KeepsAgents
NotHeldBehindAgents == T!NotHeldBehindAgents
AtMostOneInFlight == T!AtMostOneInFlight
StopKeepsQueue == T!StopKeepsQueue
PromptsSerialized == T!PromptsSerialized
=============================================================================
