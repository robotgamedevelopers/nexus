----------------------------- MODULE MuseHostTrace -----------------------------
(***************************************************************************)
(* TLC checks that a trace of the real DriverSessionManager with a Muse    *)
(* session is a behaviour of MuseHost.tla. app/drivers/tests/              *)
(* muse_host_walk.cpp writes it as MuseHostTraceData: each record names    *)
(* the step and the code's own state after it, and the request Muse was    *)
(* last given. The seam: the process host is a stand-in for Muse that      *)
(* answers one request at a time, when the walk says so.                   *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, MuseHostTraceData

CONSTANT FollowExitPolls

VARIABLES phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, i

M == INSTANCE MuseHost WITH Models <- {1, 2}, MaxPrompts <- TraceMaxPrompts, MaxChildren <- 2, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "submit"  -> M!Submit
      [] r.op = "choose"  -> M!Choose(r.m)
      [] r.op = "takes"   -> M!Takes
      [] r.op = "opens"   -> M!Opens(r.mode, r.same)
      [] r.op = "settles" -> M!Settles(r.c)
      [] r.op = "refuses" -> M!Refuses
      [] r.op = "modelok" -> M!ModelTaken
      [] r.op = "modelno" -> M!ModelRefused
      [] r.op = "stop"    -> M!Stop
      [] r.op = "ends"    -> M!TurnEnds
      [] r.op = "late"    -> M!ModelLate
      [] r.op = "stray"   -> M!Stray
      [] r.op = "exits"   -> M!Exits(FollowExitPolls /\ r.alive)
      [] r.op = "exitpoll" -> M!ExitPoll(FollowExitPolls /\ phase = "none" /\ r.alive)
      [] OTHER            -> FALSE

\* The code's state after record i - 1. ask is the last request Muse was given that waits for its answer.
Ask == CASE phase = "initialize" -> "initialize"
         [] phase = "account" -> "account/read"
         [] phase = "usage" -> "usage/refresh"
         [] phase = "open" -> "session/start"
         [] phase = "settle" -> (CASE Head(left) = "mode" -> "session/setApprovalMode"
                                   [] Head(left) = "model" -> "session/setModel"
                                   [] Head(left) = "view" -> "view/subscribe"
                                   [] Head(left) = "list" -> "subagent/list"
                                   [] OTHER -> "subagent/close")
         [] asked # 0 -> "session/setModel"
         [] turn = "runs" -> "turn/start"
         [] OTHER -> ""

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ (phase = "ready") = r.ready /\ (phase # "none") = r.alive
             /\ (turn # "none") = r.open /\ queue = r.queue /\ told = r.told
             /\ Ask = r.ask /\ (r.ask = "session/setModel" /\ asked # 0 => asked = r.model)

traceVars == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, i>>

TraceInit == M!Init /\ chosen = 0 /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

PromptInPlace == M!PromptInPlace
ReadyIsSettled == M!ReadyIsSettled
NothingStuck == M!NothingStuck
SpentHasNoTurn == M!SpentHasNoTurn
=============================================================================
