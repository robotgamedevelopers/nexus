------------------------- MODULE HarnessOwnTurnTrace -------------------------
(***************************************************************************)
(* TLC checks that a trace of the real DriverSessionManager and its        *)
(* adapter is a behaviour of HarnessOwnTurn.tla. app/drivers/tests/        *)
(* harness_own_turn_walk.cpp writes it as HarnessOwnTurnTraceData, for     *)
(* Codex or Muse: each record names the step and the code's own state      *)
(* after it. The seam: the process host stands in for the harness          *)
(* (rpc_rig.h), which begins and ends its turns when the walk says so.     *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, HarnessOwnTurnTraceData

VARIABLES run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, hold, shown, dropped, agents,
          ended, results, gave, prompts, cancelled, ending, interrupted, i

M == INSTANCE HarnessOwnTurn WITH Harness <- TraceHarness, MaxOwn <- TraceMaxOwn, MaxPrompts <- TraceMaxPrompts,
                                  MaxAgents <- TraceMaxAgents, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "submit"      -> M!Submit
      [] r.op = "stop"        -> M!Stop
      [] r.op = "ownbegins"   -> M!OwnBegins
      [] r.op = "ownends"     -> M!OwnEnds
      [] r.op = "minebegins"  -> M!MineBegins
      [] r.op = "minerefused" -> M!MineRefused
      [] r.op = "mineends"    -> M!MineEnds
      [] r.op = "holdends"    -> M!HoldEnds
      [] r.op = "agentstarts" -> M!AgentStarts
      [] r.op = "agentends"   -> M!AgentEnds
      [] OTHER                -> FALSE

\* The code's state after record i - 1. ownRuns is HarnessAdapter::own_turn_running: held or dropped and not ended, or
\* ahead of a prompt that waits for it. gave is what reached the harness in a prompt.
\* Codex marks stopped agent threads, including old ones. The walk excludes
\* results already seen in written prompts from those cancellation marks.
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ open = r.open /\ unsent = r.unsent /\ endWaits = r.endWaits /\ queued = r.queued
             /\ stopped = r.stopped /\ hold = r.hold /\ mineIn = r.mineIn /\ agents = r.agents
             /\ held = r.held /\ shown = r.shown /\ gave = r.gave
             /\ (TraceHarness = "codex" => cancelled = r.cancelled)
             /\ (quelled \/ heldRuns \/ unsent) = r.ownRuns

traceVars == <<run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, hold, shown, dropped,
               agents, ended, results, gave, prompts, cancelled, ending, interrupted, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

StoppedResult == M!StoppedResult
NothingLost == M!NothingLost
ShownOnce == M!ShownOnce
ResultsKept == M!ResultsKept
ResultsWake == M!ResultsWake
TurnIsReal == M!TurnIsReal
PromptHasItsTurn == M!PromptHasItsTurn
PromptNotFolded == M!PromptNotFolded
StopEndsDriver == M!StopEndsDriver
=============================================================================
