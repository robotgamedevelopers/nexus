------------------------------- MODULE MuseHost -------------------------------
(***************************************************************************)
(* A Muse host's start, and the model a prompt runs on                     *)
(* (app/drivers/muse_host.cpp, muse_boot.h), as v1's muse() and            *)
(* muse_prompt() ask for them (drivers/rpc/nexus_rpc/backends.py:2850-2912,*)
(* 3002-3019).                                                             *)
(*                                                                         *)
(* Every request waits for the answer to the one before: initialize; then  *)
(* the notice initialized and account/read; usage/refresh; the session's   *)
(* open; what is left to settle (the approval mode and the model when the  *)
(* open's answer says others, view/subscribe, subagent/list and a          *)
(* subagent/close for each child it holds); and only then the prompt. A    *)
(* refusal ends the host, but for the roster's, which are passed over.     *)
(*                                                                         *)
(* A model chosen since goes as session/setModel, and the prompt that      *)
(* needs it waits for the answer. Until then nothing of Muse's is about    *)
(* the open turn: only that answer, 45 s without one, or the host's end    *)
(* ends it. A host that did not answer is not used again. A choice put     *)
(* back to none cannot be told to Muse: the next turn starts a new host    *)
(* (session_settings.cpp). A host that is still starting for a prompt is   *)
(* held to the same rule each time that prompt is looked at again.         *)
(*                                                                         *)
(* Kept out: adopting a turn Muse begins itself (here such a turn's end    *)
(* only comes at a bad moment: Stray), the account hold after a refused    *)
(* check (AppDriversSignIn.tla), 45 s in the start (a refusal here), and   *)
(* what is told to the AI of a turn its host's end cut.                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS Models, MaxPrompts, MaxChildren, Fault

VARIABLES
    phase,    \* "none", "initialize", "account", "usage", "open", "settle", "ready"
    left,     \* what is still to be asked in "settle", in order; its head is asked
    told,     \* the notice initialized was sent to this host
    seen,     \* nexus reads this host's session (view/subscribe answered)
    runs,     \* the model the host runs; 0: not known to nexus
    asked,    \* the model of the session/setModel not answered; 0: none
    chosen,   \* the model chosen for the session; 0: none
    used,     \* the choice the host was last given (Runtime::settings)
    turn,     \* "none"; "waits": for session/setModel; "dropped": stopped while it waited; "runs"
    queue,    \* prompts that wait
    prompts,  \* history: prompts given
    closing,  \* an idle old host being ended for recovery; no new turn can open
    spent,    \* the host let a session/setModel's 45 s pass: the next turn starts another
    lost,     \* history: a turn that waited was closed with no word, by an end that was not its own
    wrong,    \* history: a prompt was written too early, or on another model than the one chosen
    stopped,  \* the person cancelled automatic work until they submit again
    queuedWake  \* the bounded standalone queue has a GoOn at its head

vars == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, closing, spent, lost, wrong, stopped, queuedWake>>

CoreInit ==
    /\ phase = "none" /\ left = <<>> /\ told = FALSE /\ seen = FALSE /\ runs = 0 /\ asked = 0
    /\ chosen \in Models \cup {0} /\ used = 0 /\ turn = "none" /\ queue = 0 /\ prompts = 0 /\ spent = FALSE
    /\ closing = FALSE /\ lost = FALSE /\ wrong = FALSE

Init == CoreInit /\ stopped = FALSE /\ queuedWake = FALSE

\* A prompt's line is written to the host now, which runs model r.
Write(r) == wrong' = (wrong \/ phase' # "ready" \/ ~told' \/ ~seen' \/ (chosen # 0 /\ r # chosen))

Begin == /\ phase' = "initialize" /\ told' = FALSE /\ seen' = FALSE /\ left' = <<>> /\ spent' = FALSE
         /\ used' = chosen /\ runs' = 0

\* The open turn's prompt goes, or the model goes ahead of it; the host runs r.
Send(r) ==
    IF chosen # 0 /\ chosen # r /\ Fault # "nomodel"
    THEN turn' = "waits" /\ asked' = chosen /\ runs' = chosen /\ UNCHANGED wrong
    ELSE turn' = "runs" /\ asked' = 0 /\ runs' = r /\ Write(r)

\* The host is ready and no turn is open: the first of q prompts goes, or the host is ended for a choice put back.
Next1(q, r) ==
    IF q = 0
    THEN /\ phase' = "ready" /\ left' = <<>> /\ told' = told /\ seen' = TRUE /\ queue' = 0
         /\ turn' = "none" /\ asked' = 0 /\ runs' = r /\ UNCHANGED <<used, spent, wrong>>
    ELSE IF used # 0 /\ chosen = 0
    THEN Begin /\ queue' = q /\ turn' = "none" /\ asked' = 0 /\ UNCHANGED wrong
    ELSE /\ phase' = "ready" /\ left' = <<>> /\ told' = told /\ seen' = TRUE /\ queue' = q - 1
         /\ used' = chosen /\ UNCHANGED spent /\ Send(r)

\* A host goes on with its start, a prompt waiting: to p with l left to ask, or it is ended for a choice put back.
Starts(p, l, t, s, r) ==
    IF used # 0 /\ chosen = 0 THEN Begin
    ELSE phase' = p /\ left' = l /\ told' = t /\ seen' = s /\ runs' = r /\ used' = chosen /\ UNCHANGED spent

Submit ==
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1
    /\ UNCHANGED <<chosen, lost>>
    /\ IF phase = "none" \/ (spent /\ turn = "none" /\ ~closing)
       THEN Begin /\ queue' = queue + 1 /\ UNCHANGED <<asked, turn, wrong>>
       ELSE IF phase = "ready" /\ turn = "none" /\ ~closing THEN Next1(1, runs)
       ELSE /\ queue' = queue + 1 /\ UNCHANGED <<asked, turn, wrong>>
            /\ IF phase = "ready" THEN UNCHANGED <<phase, left, told, seen, runs, used, spent>>
               ELSE Starts(phase, left, told, seen, runs)

Choose(m) ==
    /\ m # chosen /\ chosen' = m
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, used, turn, queue, prompts, spent, lost, wrong>>

Early ==  \* the prompt is written with the open (v2 before row 2.3, and before this start)
    IF queue > 0 THEN queue' = queue - 1 /\ turn' = "runs" /\ asked' = 0 /\ runs' = runs /\ Write(runs)
    ELSE UNCHANGED <<queue, turn, asked, runs, wrong>>

Takes ==
    /\ phase \in {"initialize", "account", "usage"}
    /\ UNCHANGED <<chosen, prompts, lost>>
    /\ IF Fault = "early" /\ phase = "usage"
       THEN phase' = "open" /\ UNCHANGED <<left, told, seen, used, spent>> /\ Early
       ELSE /\ Starts(CASE phase = "initialize" -> "account" [] phase = "account" -> "usage" [] OTHER -> "open",
                      left, told \/ phase = "initialize", seen, runs)
            /\ UNCHANGED <<asked, turn, queue, wrong>>

\* The open's answer: whether the session has nexus's approval mode, and whether it is on the model chosen.
Opens(mode, same) ==
    /\ phase = "open"
    /\ Starts("settle", (IF mode THEN <<>> ELSE <<"mode">>) \o (IF same \/ chosen = 0 THEN <<>> ELSE <<"model">>)
                        \o <<"view", "list">>, told, seen, chosen)
    /\ UNCHANGED <<asked, chosen, turn, queue, prompts, lost, wrong>>

\* An answer to the one asked; c: how many children the roster holds that have not ended.
Settles(c) ==
    /\ phase = "settle"
    /\ (Head(left) # "list" => c = 0)
    /\ LET l == Tail(left) \o [i \in 1..c |-> "close"] IN
       /\ UNCHANGED <<chosen, prompts, lost>>
       /\ IF l = <<>> THEN Next1(queue, runs)
          ELSE Starts(phase, l, told, seen \/ Head(left) = "view", runs) /\ UNCHANGED <<asked, turn, queue, wrong>>

Refuses ==
    /\ phase \notin {"none", "ready"}
    /\ UNCHANGED <<chosen, prompts, lost>>
    /\ IF phase = "settle" /\ Head(left) \in {"list", "close"}
       THEN IF Tail(left) = <<>> THEN Next1(queue, runs)
            ELSE Starts(phase, Tail(left), told, seen, runs) /\ UNCHANGED <<asked, turn, queue, wrong>>
       ELSE /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
            /\ runs' = 0 /\ UNCHANGED <<asked, used, turn, queue, spent, wrong>>

ModelTaken ==
    /\ asked # 0
    /\ UNCHANGED <<chosen, prompts, lost>>
    /\ IF turn = "waits" THEN UNCHANGED <<phase, left, told, seen, used, queue, spent>> /\ Send(runs)
       ELSE Next1(queue, runs)

\* The turn fails, or was stopped; what waits asks again.
ModelRefused == asked # 0 /\ UNCHANGED <<chosen, prompts, lost>> /\ Next1(queue, 0)

\* During close the old host stays in place, but no queued person prompt or recovery wake is left.
Stop ==
    /\ (closing \/ turn \in {"waits", "dropped"})
    /\ turn' = IF closing THEN "none" ELSE "dropped"
    /\ queue' = 0
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, prompts, spent, lost, wrong>>

TurnEnds == turn = "runs" /\ phase = "ready" /\ UNCHANGED <<chosen, prompts, lost>> /\ Next1(queue, runs)

\* 45 s without the answer: the turn fails, or was stopped, and what waits goes to a new host.
ModelLate ==
    /\ asked # 0 /\ asked' = 0 /\ turn' = "none"
    /\ UNCHANGED <<chosen, prompts, queue, lost, wrong>>
    /\ IF queue > 0 THEN Begin ELSE spent' = TRUE /\ runs' = 0 /\ UNCHANGED <<phase, left, told, seen, used>>

\* The end of a turn that is not the open one, which has not begun in Muse.
Stray ==
    /\ turn \in {"waits", "dropped"}
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, queue, prompts, spent, wrong>>
    /\ IF Fault = "stray" THEN turn' = "none" /\ lost' = TRUE ELSE UNCHANGED <<turn, lost>>

\* The host exits. An idle host can be replaced for waiting work in the same poll.
Exits(restarts) ==
    /\ phase # "none" /\ asked' = 0 /\ turn' = "none" /\ closing' = FALSE
    /\ UNCHANGED <<chosen, queue, prompts, lost, wrong>>
    /\ IF restarts
       THEN /\ phase = "ready" /\ turn = "none" /\ queue > 0 /\ Begin
       ELSE /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
            /\ runs' = 0 /\ spent' = FALSE /\ UNCHANGED used

\* A due recovery can queue GoOn on a live idle host and wait for its exit.
QueueRecovery(q) ==
    /\ phase = "ready" /\ turn = "none" /\ ~closing /\ q > 0 /\ queue' = q
    /\ closing' = TRUE
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, prompts, spent, lost, wrong>>

\* A later poll can start the replacement once the old host is gone and its work may run.
ExitPoll(restarts, q) ==
    /\ phase = "none" /\ queue' = q
    /\ IF restarts THEN q > 0 /\ Begin ELSE UNCHANGED <<phase, left, told, seen, runs, used, spent>>
    /\ UNCHANGED <<asked, chosen, turn, prompts, lost, wrong>>

\* Finish the old host's close. The trace checks the elapsed grace and the separate decision to start.
FinishClose(restarts) == closing /\ Fault # "stuckclose" /\ Exits(restarts)

\* Ordinary actions can only preserve or consume a queued wake. Recovery inserts at most one.
CarryWake == queuedWake' = (queuedWake /\ queue' >= queue)

Ordinary ==
    /\ UNCHANGED closing
    /\ \/ queue < MaxPrompts /\ Submit /\ stopped' = FALSE /\ CarryWake
       \/ Stop /\ stopped' = TRUE /\ queuedWake' = FALSE
       \/ /\ UNCHANGED stopped
          /\ \/ \E m \in Models \cup {0} : Choose(m)
             \/ /\ ~closing
                /\ \/ Takes \/ Refuses \/ ModelTaken \/ ModelRefused \/ ModelLate \/ TurnEnds
                   \/ Stray
                   \/ \E a, b \in BOOLEAN : Opens(a, b)
                   \/ \E c \in 0..MaxChildren : Settles(c)
          /\ CarryWake

CompleteClose ==
    /\ UNCHANGED <<stopped, queuedWake>>
    /\ \/ FinishClose(FALSE)
       \/ ~stopped /\ queue > 0 /\ FinishClose(TRUE)

RecoverLiveHost ==
    IF queuedWake /\ Fault # "duplicatewake"
    THEN QueueRecovery(queue)
    ELSE queue < MaxPrompts /\ QueueRecovery(queue + 1)

RecoverWork ==
    /\ ~stopped
    /\ UNCHANGED stopped
    /\ queuedWake' = TRUE
    /\ \/ RecoverLiveHost
       \/ ~queuedWake /\ queue < MaxPrompts
          /\ UNCHANGED closing /\ (\E restarts \in BOOLEAN : ExitPoll(restarts, queue + 1))

Next ==
    \/ Ordinary
    \/ CompleteClose
    \/ RecoverWork
    \/ /\ UNCHANGED <<stopped, queuedWake>>
       /\ \/ ~closing /\ Exits(FALSE)
          \/ ~closing /\ ~stopped /\ Exits(TRUE)
          \/ ~stopped /\ UNCHANGED closing /\ ExitPoll(TRUE, queue)

\* Eventual completion is conditional on fair close polling. TLC here proves neither the 2 s deadline
\* nor a requirement to start a replacement. The clocked trace checks the implementation's grace.
Spec == Init /\ [][Next]_vars /\ WF_vars(CompleteClose)

ClosingProgress == closing ~> ~closing

\* A wake was held pending an external gate and is still queued when work recovery becomes due.
\* Start at that boundary to check deduplication without modeling the gate or relaxing NothingStuck.
DedupEntry ==
    /\ phase = "ready" /\ left = <<>> /\ told = TRUE /\ seen = TRUE
    /\ runs = 0 /\ asked = 0 /\ chosen = 0 /\ used = 0 /\ turn = "none"
    /\ queue = 1 /\ prompts = 1 /\ closing = FALSE /\ spent = FALSE
    /\ lost = FALSE /\ wrong = FALSE /\ stopped = FALSE /\ queuedWake = TRUE

DedupSpec == DedupEntry /\ [][RecoverWork]_vars
DedupCanClose == ~closing => ENABLED RecoverWork
DedupQueueKept == queue = 1 /\ queuedWake

TypeOK ==
    /\ phase \in {"none", "initialize", "account", "usage", "open", "settle", "ready"}
    /\ turn \in {"none", "waits", "dropped", "runs"} /\ queue \in 0..MaxPrompts
    /\ closing \in BOOLEAN

\* A prompt goes only to a host that is ready, told, read, and on the model chosen for the session.
PromptInPlace == ~wrong
\* A turn that waits for the model is closed by that answer, its time, or the host's end.
WaitingTurnKept == ~lost
\* The host is ready only when nothing is left to ask.
ReadyIsSettled == phase = "ready" => left = <<>> /\ told /\ seen
\* A prompt that waits has a host on its way or a turn ahead of it.
NothingStuck == queue > 0 => phase # "ready" \/ turn # "none" \/ closing
CloseHasWork == closing => phase = "ready" /\ turn = "none" /\ asked = 0 /\ (queue > 0 \/ stopped)
\* A host that did not answer has no turn.
SpentHasNoTurn == spent => turn = "none" /\ (queue = 0 \/ closing)
StoppedDoesNotRestart == stopped => phase \in {"none", "ready"} /\ queue = 0
QueuedWakeHasPrompt == queuedWake => queue > 0
WaitsForAnAnswer == turn \in {"waits", "dropped"} <=> asked # 0
=============================================================================
