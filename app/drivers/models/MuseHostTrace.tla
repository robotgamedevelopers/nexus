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

CONSTANTS FollowExitPolls, IncludeGoOn

VARIABLES phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, closing, closeAt, wakeHead, i

M == INSTANCE MuseHost WITH Models <- {1, 2}, MaxPrompts <- TraceMaxPrompts, MaxChildren <- 2, Fault <- "none"

ASSUME Len(Trace) >= 1

core == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong>>

IsExitPoll(r) == r.op \in {"exits", "exitpoll", "recoverypoll"}

RecoveryDue(p) ==
    /\ p.recoveryOwed /\ p.now >= p.recoveryAt /\ ~p.held /\ ~p.reaping /\ ~p.closing
    /\ phase \in {"none", "ready"} /\ turn = "none" /\ ~closing

AddWake(p) == IncludeGoOn /\ RecoveryDue(p) /\ p.recoveryWork /\ ~wakeHead

StartClose(p) == RecoveryDue(p) /\ p.recoveryWork /\ phase = "ready" /\ p.idle

PollExit(p) ==
    LET q == queue + (IF AddWake(p) THEN 1 ELSE 0) IN
    IF closing
    THEN IF p.exitReady \/ p.now >= closeAt + TraceCloseGrace
         THEN M!FinishClose(FollowExitPolls /\ ~p.held)
         ELSE UNCHANGED <<core, closing>>
    ELSE IF p.reaping THEN UNCHANGED <<core, closing>>
    ELSE IF StartClose(p) THEN
         IF q > 0 THEN M!QueueRecovery(q) ELSE UNCHANGED <<core, closing>>
    ELSE IF p.exiting
         THEN M!Exits(FollowExitPolls /\ phase = "ready" /\ turn = "none" /\ q > 0
                       /\ ~(p.down /\ ~RecoveryDue(p)) /\ ~p.held /\ ~p.failedStartLimit)
    ELSE /\ UNCHANGED closing
         /\ IF phase = "none"
             THEN LET starts == q > 0 /\ ~p.held /\ (RecoveryDue(p) \/
                                 (IF p.workOwed THEN p.polled ELSE ~p.down))
                  IN M!ExitPoll(FollowExitPolls /\ starts, q)
             ELSE UNCHANGED core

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
             /\ (turn # "none") = r.open /\ queue = r.queue /\ told = r.told /\ wakeHead = r.wakeHead
             /\ closing = r.recoveryClosing
             /\ (IF wakeHead THEN 1 ELSE 0) = r.wakes
             /\ Ask = r.ask /\ (r.ask = "session/setModel" /\ asked # 0 => asked = r.model)

traceVars == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, closing, closeAt, wakeHead, i>>

TraceInit == M!Init /\ chosen = 0 /\ closeAt = 0 /\ wakeHead = FALSE /\ i = 1
TraceNext ==
    /\ i <= Len(Trace)
    /\ LET r == Trace[i] IN
       /\ IF IsExitPoll(r) THEN PollExit(r.poll) ELSE Step(r) /\ UNCHANGED closing
       /\ closeAt' = IF ~closing /\ closing' THEN r.poll.now ELSE IF closing' THEN closeAt ELSE 0
       /\ wakeHead' = ((wakeHead /\ queue' >= queue) \/ (IsExitPoll(r) /\ AddWake(r.poll)))
    /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

PromptInPlace == M!PromptInPlace
ReadyIsSettled == M!ReadyIsSettled
NothingStuck == M!NothingStuck
SpentHasNoTurn == M!SpentHasNoTurn
CloseHasWork == M!CloseHasWork
=============================================================================
