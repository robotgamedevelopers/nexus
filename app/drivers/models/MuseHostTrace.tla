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

CONSTANTS FollowExitPolls, IncludeGoOn, ForgetCut

VARIABLES phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, closing, closeAt, refused, wakes, openWake, stopped, debt, i

WakeAtHead == IF Len(wakes) = 0 THEN FALSE ELSE Head(wakes)

WakePosition == LET positions == {j \in DOMAIN wakes : wakes[j]} IN
                IF positions = {} THEN 0 ELSE CHOOSE j \in positions : \A k \in positions : j <= k

M == INSTANCE MuseHost WITH wakePos <- WakePosition, Models <- {1, 2}, MaxPrompts <- TraceMaxPrompts, MaxChildren <- 2, Fault <- "none"

ASSUME Len(Trace) >= 1

core == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong>>

IsExitPoll(r) == r.op \in {"exits", "exitpoll", "recoverypoll"}

RecoveryDue(p) ==
    /\ debt.owed /\ p.now >= debt.due /\ ~p.held /\ ~p.reaping /\ ~p.closing
    /\ phase \in {"none", "ready"} /\ turn = "none" /\ ~closing

AddWake(p) == IncludeGoOn /\ RecoveryDue(p) /\ debt.work /\ ~WakeAtHead

RetainsOpener == turn = "waits" /\ ~openWake

\* The refusal belongs to the selected model, so an exit alone cannot release its waiting prompt.
RefusedModelHeld == refused # 0 /\ chosen = refused

StartClose(p) == RecoveryDue(p) /\ debt.work /\ phase = "ready" /\ p.idle

PollExit(p) ==
    LET q == queue + (IF AddWake(p) THEN 1 ELSE 0) IN
    IF closing
    THEN IF p.exitReady \/ p.now >= closeAt + TraceCloseGrace
         THEN M!FinishClose(FollowExitPolls /\ queue > 0 /\ ~stopped /\ ~p.held /\ ~RefusedModelHeld)
         ELSE UNCHANGED <<core, closing>>
    ELSE IF p.reaping THEN UNCHANGED <<core, closing>>
    ELSE IF StartClose(p) THEN
         IF q > 0 THEN M!QueueRecovery(q) ELSE UNCHANGED <<core, closing>>
    ELSE IF p.exiting
         THEN M!Exits(FollowExitPolls /\ phase = "ready" /\ turn = "none" /\ q > 0
                       /\ ~(p.down /\ ~RecoveryDue(p)) /\ ~p.held /\ ~RefusedModelHeld
                       /\ ~p.failedStartLimit, RetainsOpener)
    ELSE /\ UNCHANGED closing
         /\ IF phase = "none"
             THEN LET starts == q > 0 /\ ~p.held /\ ~RefusedModelHeld /\ (RecoveryDue(p) \/
                                 (IF p.workOwed THEN p.polled ELSE ~p.down))
                  IN M!ExitPoll(FollowExitPolls /\ starts, q)
             ELSE UNCHANGED core

Step(r) ==
    CASE r.op = "submit"  -> M!Submit
      [] r.op = "choose"  -> M!Choose(r.m)
      [] r.op = "takes"   -> M!Takes(RefusedModelHeld)
      [] r.op = "opens"   -> M!Opens(r.mode, r.same)
      [] r.op = "settles" -> M!Settles(r.c)
      [] r.op = "refuses" -> M!Refuses
      [] r.op = "modelok" -> M!ModelTaken
      [] r.op = "modelno" -> M!ModelRefused(RetainsOpener)
      [] r.op = "stop"    -> M!Stop
      [] r.op \in {"ends", "failedend"} -> M!TurnEnds
      [] r.op = "late"    -> M!ModelLate(RetainsOpener)
      [] r.op = "pollretained" -> M!PollRetained(RecoveryDue(r.poll))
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
             /\ (turn # "none") = r.open /\ queue = r.queue /\ told = r.told
             /\ closing = r.recoveryClosing /\ stopped = r.stopped /\ debt = r.debt
             /\ wakes = r.wakes /\ openWake = r.openWake
             /\ Ask = r.ask /\ (r.ask = "session/setModel" /\ asked # 0 => asked = r.model)

traceVars == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, closing, closeAt, refused, wakes, openWake, stopped, debt, i>>

\* Queue item tags before any head taken by the action. A deferred person is restored ahead of
\* everything waiting, including a synthetic recovery wake. A synthetic opener is not restored.
BeforeTake(r) ==
    CASE r.op = "stop" -> <<>>
      [] r.op = "submit" -> Append(wakes, FALSE)
      [] r.op \in {"modelno", "late"} /\ RetainsOpener -> <<FALSE>> \o wakes
      [] IsExitPoll(r) ->
           IF ~closing /\ ~r.poll.reaping /\ ~StartClose(r.poll) /\ r.poll.exiting /\ RetainsOpener THEN <<FALSE>> \o wakes
           ELSE IF AddWake(r.poll) THEN <<TRUE>> \o wakes ELSE wakes
      [] OTHER -> wakes

TakesHead(r) ==
    /\ turn' \in {"waits", "runs"}
    /\ CASE r.op \in {"ends", "failedend", "modelno"} -> TRUE
          [] r.op = "modelok" -> turn = "dropped"
          [] OTHER -> turn = "none"

\* Recovery is predicted from events. The walk's post-step fields are only observations.
Waits == <<5000, 30000, 120000>>
NoDebt == [owed |-> FALSE, work |-> FALSE, due |-> 0, wait |-> 0, count |-> 0, forget |-> 0]
Settle(d) == [d EXCEPT !.owed = FALSE, !.work = FALSE]
Owe(d, work, now) ==
    IF d.count = Len(Waits) THEN d
    ELSE IF d.owed THEN [d EXCEPT !.work = @ \/ work]
    ELSE LET delay == Waits[d.count + 1] IN
         [d EXCEPT !.owed = TRUE, !.work = work, !.due = now + delay, !.wait = delay]
Ran(d, now) ==
    [Settle(d) EXCEPT !.count = @ + 1, !.forget = IF d.count = 0 THEN now + 600000 ELSE @]

\* Every response poll starts mid-boot or mid-turn. Recovery can run at an exit or a retained prompt poll.
\* An unwritten person prompt is itself the retry. Only a cut without that opener needs GoOn.
NextDebt(r) ==
    LET p == r.poll
        polls == r.op \notin {"submit", "choose", "stop"} /\ ~p.reaping
        d == IF (IsExitPoll(r) \/ r.op = "pollretained") /\ RecoveryDue(p) THEN Ran(debt, p.now)
             ELSE IF polls /\ ~debt.owed /\ p.healthy /\ p.now >= debt.forget
                  THEN [debt EXCEPT !.count = 0] ELSE debt
        exited == IsExitPoll(r) /\ p.exiting /\ ~closing /\ ~p.reaping /\ ~StartClose(p)
        cut == exited /\ turn \in {"waits", "runs"}
        failed == r.op = "failedend" \/ (r.op \in {"late", "modelno"} /\ turn = "waits" /\ ~RetainsOpener)
        retry == r.op = "late" /\ RetainsOpener
        bootFailed == r.op = "refuses" /\ phase' = "none"
        next == IF ForgetCut /\ cut THEN d
                ELSE IF exited \/ failed \/ retry \/ bootFailed THEN Owe(d, (cut /\ ~RetainsOpener) \/ failed, p.now)
                ELSE IF r.op = "stop" THEN [d EXCEPT !.work = FALSE] ELSE d
    IN IF TakesHead(r) THEN Settle(next) ELSE next

TraceInit == M!CoreInit /\ stopped = FALSE /\ debt = NoDebt /\ chosen = 0 /\ closeAt = 0 /\ wakes = <<>> /\ openWake = FALSE /\ i = 1
TraceNext ==
    /\ i <= Len(Trace)
    /\ LET r == Trace[i] IN
       /\ IF IsExitPoll(r) THEN PollExit(r.poll) ELSE Step(r) /\ UNCHANGED closing
       /\ stopped' = (r.op = "stop" \/ (stopped /\ r.op # "submit"))
       /\ debt' = NextDebt(r)
       /\ closeAt' = IF ~closing /\ closing' THEN r.poll.now ELSE IF closing' THEN closeAt ELSE 0
       /\ r.op \notin {"submit", "modelno"} => UNCHANGED refused
       /\ LET q == BeforeTake(r) IN
          IF TakesHead(r)
          THEN IF Len(q) = 0 THEN FALSE ELSE wakes' = Tail(q) /\ openWake' = Head(q)
          ELSE /\ wakes' = q /\ openWake' = (turn' # "none" /\ openWake)
    /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

PromptInPlace == M!PromptInPlace
ReadyIsSettled == M!ReadyIsSettled
NothingStuck == M!NothingStuck
SpentHasNoTurn == M!SpentHasNoTurn
WaitingTurnKept == M!WaitingTurnKept
CloseHasWork == M!CloseHasWork
StoppedDoesNotRestart == M!StoppedDoesNotRestart
StopEndsHost == M!StopEndsHost
=============================================================================
