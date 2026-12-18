---------------------------- MODULE RpcWakeTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real rpc driver's wake *)
(* (drivers/rpc/nexus_rpc: serve, Turn.run, Turn.idle, Turn.release, and   *)
(* Codex's backend) is a behaviour of RpcWake.tla. The trace is written by *)
(* drivers/rpc/wake_walk.py (a seeded random walk over Codex's app server, *)
(* the server's rules for a wake, a stop and a recovery, the person, and   *)
(* the driver's crash) as RpcWakeTraceData.tla beside this module. Each    *)
(* record names the step, with its agent, and the driver's state, running  *)
(* agents, held results, count, busy line, unread lines, and the server's  *)
(* unread lines with the results each send's prompt names, after it; a     *)
(* server read says whether friend notes were ready. TraceMatches requires *)
(* the spec's to equal the code's; a step the spec cannot take is a        *)
(* deadlock. The model's invariants are checked on the trace.              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, RpcWakeTraceData

VARIABLES d, up, run, pend, gave, cut, lost, spawned, children, dq, sq, sOpen, sCount, busy, sBusy, prompts, waiting,
          stops, owe, i

W == INSTANCE RpcWake WITH Agents <- TraceAgents, MaxPrompt <- TraceMaxPrompt, MaxStop <- TraceMaxStop

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "spawn"       -> W!Spawn(r.a)
      [] r.op = "finish"      -> W!Finish(r.a)
      [] r.op = "interrupt"   -> W!Interrupted(r.a)
      [] r.op = "taken"       -> W!Taken
      [] r.op = "turn-end"    -> W!TurnEndWith("fixed", "fixed")
      [] r.op = "turn-refused" -> W!TurnRefused("keep", "fixed")
      [] r.op = "recover"     -> W!RecoverWith("keep")
      [] r.op = "wake"        -> W!Wake
      [] r.op = "timeout"     -> W!Timeout("fixed")
      [] r.op = "host-closes" -> W!HostCloses("fixed")
      [] r.op = "dread"       -> W!DRead("fixed")
      [] r.op = "crash"       -> W!Crash
      [] r.op = "type"        -> W!Type
      [] r.op = "write"       -> W!Write
      [] r.op = "stop"        -> W!Stop
      [] r.op = "sread"       -> W!SReadNotes("idle", "fixed", r.notes)
      [] r.op = "restart"     -> W!Restart
      [] OTHER                -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ d = r.d /\ up = r.up /\ run = r.run /\ pend = r.pend /\ children = r.children /\ busy = r.busy /\ dq = r.dq
             /\ sq = r.sq

traceVars == <<d, up, run, pend, gave, cut, lost, spawned, children, dq, sq, sOpen, sCount, busy, sBusy, prompts, waiting,
               stops, owe, i>>

TraceInit == W!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
RpcWakeSpec == W!SafeSpec
TypeOK == W!TypeOK
OneTurn == W!OneTurn
ResultsKept == W!ResultsKept
GivenOnce == W!GivenOnce
Accounted == W!Accounted
CountExact == W!CountExact
WokeHolds == W!WokeHolds
GreyMeansStopped == W!GreyMeansStopped
BusyExact == W!BusyExact
=============================================================================
