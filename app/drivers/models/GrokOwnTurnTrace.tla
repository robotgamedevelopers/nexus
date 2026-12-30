--------------------------- MODULE GrokOwnTurnTrace ---------------------------
(***************************************************************************)
(* TLC checks that a trace of the real DriverSessionManager and its Grok   *)
(* adapter is a behaviour of GrokOwnTurn.tla. app/drivers/tests/           *)
(* grok_own_turn_walk.cpp writes it as GrokOwnTurnTraceData: each record   *)
(* names the step and the code's own state after it. The seam: the process *)
(* host is a stand-in for Grok that runs one prompt at a time and says what*)
(* the recorded one says (drivers/rpc/fixtures/grok-1.0.88-*.json).        *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, GrokOwnTurnTraceData

VARIABLES run, mineIn, ans, results, n, open, unsent, queued, held, heldRuns, ends, quelled, stopped, shown, dropped,
          prompts, folded, cancelled, ending, i

M == INSTANCE GrokOwnTurn WITH MaxOwn <- TraceMaxOwn, MaxPrompts <- TraceMaxPrompts, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "childends"  -> M!ChildEnds
      [] r.op = "submit"     -> M!Submit
      [] r.op = "stop"       -> M!Stop
      [] r.op = "ownbegins"  -> M!OwnBegins
      [] r.op = "ownends"    -> M!OwnEnds
      [] r.op = "minebegins" -> M!MineBegins
      [] r.op = "mineends"   -> M!MineEnds
      [] r.op = "answerread" -> M!AnswerRead
      [] OTHER               -> FALSE

\* The code's state after record i - 1. ownRuns is HarnessAdapter::own_turn_running; mineIn is what reached Grok.
\* The adapter consumes stopped child IDs as their result prompts begin.
\* Compare both the live markers and the history of dropped results, including
\* held lines discarded when the person stopped the parent.
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ open = r.open /\ unsent = r.unsent /\ queued = r.queued /\ stopped = r.stopped
             /\ held = r.held /\ shown = r.shown /\ mineIn = r.mineIn
             /\ cancelled = r.cancelled
             /\ (cancelled \cap ((n + 1)..(n + results))) = r.pendingCancelled
             /\ (quelled \/ ends > 0 \/ heldRuns) = r.ownRuns

traceVars == <<run, mineIn, ans, results, n, open, unsent, queued, held, heldRuns, ends, quelled, stopped, shown,
               dropped, prompts, folded, cancelled, ending, i>>

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

StoppedResult == M!StoppedResult
NothingLost == M!NothingLost
ShownOnce == M!ShownOnce
PromptNotFolded == M!PromptNotFolded
WakeCloses == M!WakeCloses
PromptOnTheWay == M!PromptOnTheWay
StopEndsDriver == M!StopEndsDriver
=============================================================================
