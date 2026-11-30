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
(* driver's exits and child agents, and whether it steers. Each step is    *)
(* the spec's, by the branch that ends in the code's state; a step that    *)
(* no branch of the spec takes there is a deadlock. TraceMatches holds on  *)
(* every state, and the model's invariants are checked on the trace.       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, TakeQueueTraceData

VARIABLES s, ids, queued, written, killed, i

Q == INSTANCE TakeQueue WITH Prompts <- TracePrompts, MaxExits <- TraceMaxExits, MaxAgents <- TraceMaxAgents,
                             Fault <- "none"
\* The same spec with the empty Enter free to stop the open turn whatever runs (the fault stopagents). A take step is
\* the spec's or, while child agents run, the fault's: every step the fault adds stops the turn under them and sets
\* killed, so KeepsAgents, not a deadlock, judges a code that does it: the property is bound to the trace.
QA == INSTANCE TakeQueue WITH Prompts <- TracePrompts, MaxExits <- TraceMaxExits, MaxAgents <- TraceMaxAgents,
                              Fault <- "stopagents"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"   -> Q!Send
      [] r.op = "queue"  -> Q!Queue
      [] r.op = "stop"   -> Q!Stop
      [] r.op = "take"   -> Q!TakeQueue \/ (s.agents > 0 /\ QA!TakeQueue)
      [] r.op = "agent+" -> Q!AgentStarts
      [] r.op = "agent-" -> Q!AgentEnds
      [] r.op = "done"   -> Q!Done
      [] r.op = "exit"   -> Q!Exit
      [] r.op = "hello"  -> Q!Hello
      [] OTHER           -> FALSE

\* The supervisor state x is the code's in record r.
Is(x, r) ==
    /\ x.phase = r.phase /\ x.turns = r.turns /\ x.waiting = r.waiting /\ x.queue = r.queue
    /\ x.join = r.join /\ x.exits = r.exits /\ x.agents = r.agents /\ x.steers = r.steers
    /\ x.into = r.into

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => Is(s, Trace[i - 1])

traceVars == <<s, ids, queued, written, killed, i>>

TraceInit == Q!Init /\ i = 1

\* The spec's step, by the one of its branches (a hello that steers or not, a done that took in what was written into
\* the turn or not) that ends in the code's state: a step none of whose branches does is a deadlock.
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(s', Trace[i]) /\ i' = i + 1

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
