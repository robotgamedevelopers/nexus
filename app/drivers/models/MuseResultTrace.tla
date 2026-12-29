---------------------------- MODULE MuseResultTrace ----------------------------
EXTENDS Naturals, Sequences, MuseResultTraceData

VARIABLES run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, hold, shown, dropped,
          agents, ended, results, gave, cancelled, retasked, interrupted, prompts, i
M == INSTANCE HarnessOwnTurn WITH Harness <- "muse", MaxOwn <- 1, MaxPrompts <- 3, MaxAgents <- 2, Fault <- "none"

Spawn == <<"submit", "minebegins", "agentstarts">>
Finish == <<"mineends">>
StopLift == <<"stop", "lift">>
Ready == <<"agentends1">>
Fresh == <<"agentends2">>
Batch == Ready \o Fresh
Resume == <<"stop", "mineends", "lift", "submit", "minebegins">>
\* The same cancelled child completes before or after the parent and the stop.
\* Mixed batches complete while idle, while active, or during a credit hold.
Inputs == Spawn \o
    (CASE Scenario = 1 -> Ready \o Finish \o StopLift
       [] Scenario = 2 -> StopLift \o Ready \o Finish
       [] Scenario = 3 -> Finish \o StopLift \o Ready
       [] Scenario = 4 -> Finish \o StopLift \o Spawn \o Finish \o Batch
       [] Scenario = 5 -> Finish \o Ready \o StopLift
       [] Scenario = 6 -> Finish \o StopLift \o Spawn \o Batch \o Finish
       [] Scenario = 7 -> Finish \o StopLift \o Spawn \o Finish \o <<"submit", "minerefused">> \o Batch
       [] Scenario = 8 -> Finish \o StopLift \o Spawn \o Fresh \o Finish \o Ready
       [] Scenario = 9 -> Finish \o StopLift \o Spawn \o Ready \o Finish \o Fresh
       [] Scenario = 10 -> Resume \o <<"retask", "running">> \o Finish \o Ready
       [] Scenario = 11 -> Resume \o <<"running">> \o Finish \o Ready)
    \o <<"ownbegins">>

state == <<run, mineIn, n, open, unsent, endWaits, queued, held, heldRuns, quelled, stopped, hold, shown, dropped,
           agents, ended, results, gave, cancelled, retasked, interrupted, prompts>>

Step(op) ==
    CASE op = "submit" -> M!Submit
      [] op = "minebegins" -> M!MineBegins
      [] op = "mineends" -> M!MineEnds
      [] op = "minerefused" -> M!MineRefused
      [] op = "agentstarts" -> M!AgentStarts
      [] op = "agentends1" -> M!AgentEndsId(1)
      [] op = "agentends2" -> M!AgentEndsId(2)
      [] op = "retask" -> M!Retask(1)
      [] op = "running" -> 1 \in M!Running /\ UNCHANGED state
      [] op = "stop" -> M!Stop
      [] op = "lift" -> M!Lift
      [] op = "ownbegins" -> M!OwnBegins

Init == M!Init /\ i = 0
Next == IF i < Len(Inputs) THEN /\ i' = i + 1 /\ Step(Inputs[i+1])
        ELSE UNCHANGED <<state, i>>

TraceMatches ==
    /\ Len(Trace) = Len(Inputs)
    /\ (i > 0 => LET r == Trace[i] IN
         /\ r.op = Inputs[i]
         /\ r.open = open /\ r.agents = agents /\ r.stopped = stopped /\ r.hold = hold
         /\ r.ready = results /\ r.cancelled = cancelled
         /\ r.writes = prompts
         /\ r.interrupted = (Inputs[i] = "ownbegins" /\ quelled)
         /\ r.summary = (IF held # {} THEN "fresh" ELSE "none"))
StoppedResult == M!StoppedResult
ResultsKept == M!ResultsKept
=============================================================================
