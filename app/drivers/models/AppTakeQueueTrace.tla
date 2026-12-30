------------------------- MODULE AppTakeQueueTrace -------------------------
(* Trace validation: a seeded walk over the real session manager
   (app/drivers/tests/take_queue_walk.cpp) is a behaviour of AppTakeQueue.tla.
   Each record names the step and what the manager and the driver's lines show
   after it: the phase, the open turn's prompts, the queue, what was written
   into the turn, the join and the child agents. A step no branch of the spec
   takes to that state is a deadlock. An empty Enter may also take the
   stopagents fault's step, so that KeepsAgents, and not a deadlock, judges a
   code that stops a turn under its child agents. *)
EXTENDS Naturals, Sequences, TLC, AppTakeQueueTraceData

VARIABLES s, ids, mine, dropped, written, killed, asked, waited, split, i

M == INSTANCE AppTakeQueue WITH Prompts <- TracePrompts, MaxExits <- TraceMaxExits, MaxAgents <- TraceMaxAgents,
                                Fault <- "none"
F == INSTANCE AppTakeQueue WITH Prompts <- TracePrompts, MaxExits <- TraceMaxExits, MaxAgents <- TraceMaxAgents,
                                Fault <- "stopagents"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"   -> M!Send
      [] r.op = "peer"   -> M!Peer
      [] r.op = "take"   -> M!Take \/ (s.agents > 0 /\ F!Take)
      [] r.op = "slate"  -> M!Slate
      [] r.op = "agent+" -> M!AgentStarts
      [] r.op = "agent-" -> M!AgentEnds
      [] r.op = "call+"  -> M!CallStarts
      [] r.op = "call-"  -> M!CallEnds
      [] r.op = "done"   -> M!Done
      [] r.op = "own+"   -> M!OwnBegins
      [] r.op = "own-"   -> M!OwnEnds
      [] r.op = "error"  -> M!Error
      [] r.op = "nologin" -> M!NoLogin
      [] r.op = "signedin" -> M!SignedIn
      [] r.op = "exit"   -> M!Exit
      [] OTHER           -> FALSE

Is(x, r) ==
    /\ x.phase = r.phase /\ x.turn = r.turn /\ x.join = r.join /\ x.held = r.held
    /\ x.agents = r.agents /\ x.into = r.into /\ x.unsent = r.unsent /\ x.call = r.call
    /\ [k \in 1..Len(x.q) |-> [ids |-> x.q[k].ids, peer |-> x.q[k].peer]] = r.q

traceVars == <<s, ids, mine, dropped, written, killed, asked, waited, split, i>>
TraceInit == M!Init /\ s.steers = TraceSteers /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(s', Trace[i]) /\ i' = i + 1
End == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ End]_traceVars

TraceMatches == i > 1 => Is(s, Trace[i - 1])
TraceTypeOK == M!TypeOK
TraceOnceInOrder == M!OnceInOrder
TracePeersOnce == M!PeersOnce
TraceIntoOpenTurn == M!IntoOpenTurn
TraceUnsentIsOpen == M!UnsentIsOpen
TraceKeepsAgents == M!KeepsAgents
TraceEndsCall == M!EndsCall
TraceCallInTurn == M!CallInTurn
TraceJoinTakesAll == M!JoinTakesAll
TraceJoinOnlyIfAsked == M!JoinOnlyIfAsked
TraceNeverStuck == M!NeverStuck
TraceStopEndsDriver == M!StopEndsDriver
=============================================================================
