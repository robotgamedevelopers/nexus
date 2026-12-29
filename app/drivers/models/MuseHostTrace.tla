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

VARIABLES phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong,
          astate, twice, dropped, wordy, cmds, wakeHead, i

M == INSTANCE MuseHost WITH Models <- {1, 2}, MaxPrompts <- TraceMaxPrompts, MaxChildren <- 2, Fault <- "none"

ASSUME Len(Trace) >= 1

IsExitPoll(r) == r.op \in {"exits", "exitpoll"}

RecoveryDue(p) ==
    /\ p.recoveryOwed /\ p.now >= p.recoveryAt /\ ~p.held /\ ~p.reaping /\ ~p.closing
    /\ phase \in {"none", "ready"} /\ turn = "none"

AddWake(p) == IncludeGoOn /\ RecoveryDue(p) /\ p.recoveryWork /\ ~wakeHead

PollExit(p) ==
    LET q == queue + (IF AddWake(p) THEN 1 ELSE 0) IN
    IF p.reaping THEN UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong,
                                   astate, twice, dropped, wordy, cmds>>
    ELSE IF p.exiting
         THEN IF RecoveryDue(p) /\ p.recoveryWork
              THEN M!QueueRecovery(q)
              ELSE M!Exits(FollowExitPolls /\ phase = "ready" /\ turn = "none" /\ q > 0
                            /\ ~(p.down /\ ~RecoveryDue(p)) /\ ~p.held /\ ~p.failedStartLimit)
         ELSE IF phase = "none"
              THEN LET starts == q > 0 /\ ~p.held /\ (RecoveryDue(p) \/
                                (IF p.workOwed THEN p.polled ELSE ~p.down))
                   IN M!ExitPoll(FollowExitPolls /\ starts, q)
              ELSE UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong,
                                   astate, twice, dropped, wordy, cmds>>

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
      [] r.op = "sendstart" -> M!SendStart
      [] r.op = "busy"    -> M!StartBusy(r.words)
      [] r.op = "resent"  -> M!StartResent
      [] r.op = "took"    -> M!StartTook
      [] r.op = "own"     -> M!OwnEnds
      [] r.op = "handover" -> M!Handover
      [] r.op = "stopnow" -> M!StopNow
      [] r.op = "account" -> M!AccountKept
      [] IsExitPoll(r)    -> PollExit(r.poll)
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
             /\ (IF wakeHead THEN 1 ELSE 0) = r.wakes
             /\ Ask = r.ask /\ (r.ask = "session/setModel" /\ asked # 0 => asked = r.model)

traceVars == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong,
              astate, twice, dropped, wordy, cmds, wakeHead, i>>

FreshCmd(r) ==
    IF r.op = "sendstart" \/ r.op = "resent"
    THEN r.cmd # "" /\ r.cmd \notin cmds /\ cmds' = cmds \cup {r.cmd}
    ELSE UNCHANGED cmds

TraceInit == M!Init /\ chosen = 0 /\ wakeHead = FALSE /\ i = 1 /\ cmds = {}
TraceNext ==
    /\ i <= Len(Trace)
    /\ LET r == Trace[i] IN
       /\ Step(r) /\ FreshCmd(r)
       /\ wakeHead' = ((wakeHead /\ queue' >= queue) \/ (IsExitPoll(r) /\ AddWake(r.poll)))
    /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

PromptInPlace == M!PromptInPlace
ReadyIsSettled == M!ReadyIsSettled
NothingStuck == M!NothingStuck
SpentHasNoTurn == M!SpentHasNoTurn
TakenOnce == M!TakenOnce
WaitKept == M!WaitKept
NoOrphanWait == M!NoOrphanWait
=============================================================================
