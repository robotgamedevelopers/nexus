--------------------------- MODULE TakeQueueTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real supervisor and    *)
(* the shipped server policy's take_queue is a behaviour of TakeQueue.tla. *)
(* The trace is written by tests/server/take_queue_walk.cpp (a seeded      *)
(* random walk: the person sends, queues, stops and presses an empty       *)
(* Enter; the driver, which names steer or not in its hello, starts and    *)
(* ends child agents, takes in what was written into its turn or not,      *)
(* answers, exits and says hello) as TakeQueueTraceData.tla beside this    *)
(* module. Each record names the step and the supervisor's state after it: *)
(* its phase, the open turn's prompts, the prompts waiting and queued and  *)
(* written into the turn (by id), whether the next take is joined, the     *)
(* driver's exits and child agents, and whether it steers. TraceMatches    *)
(* requires the spec's to equal the code's; a step the spec cannot take is *)
(* a deadlock. The model's invariants are checked on the trace.            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, TakeQueueTraceData

VARIABLES s, ids, queued, written, killed, i

Q == INSTANCE TakeQueue WITH Prompts <- TracePrompts, MaxExits <- TraceMaxExits, MaxAgents <- TraceMaxAgents,
                             Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"   -> Q!Send
      [] r.op = "queue"  -> Q!Queue
      [] r.op = "stop"   -> Q!Stop
      [] r.op = "take"   -> Q!TakeQueue
      [] r.op = "agent+" -> Q!AgentStarts
      [] r.op = "agent-" -> Q!AgentEnds
      [] r.op = "done"   -> Q!Done
      [] r.op = "exit"   -> Q!Exit
      [] r.op = "hello"  -> Q!Hello
      [] OTHER           -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ s.phase = r.phase /\ s.turns = r.turns /\ s.waiting = r.waiting /\ s.queue = r.queue
             /\ s.join = r.join /\ s.exits = r.exits /\ s.agents = r.agents /\ s.steers = r.steers
             /\ s.into = r.into

traceVars == <<s, ids, queued, written, killed, i>>

TraceInit == Q!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
OneTurn == Q!OneTurn
IntoOpenTurn == Q!IntoOpenTurn
QueuedOnceInOrder == Q!QueuedOnceInOrder
WrittenOnce == Q!WrittenOnce
KeepsAgents == Q!KeepsAgents
=============================================================================
