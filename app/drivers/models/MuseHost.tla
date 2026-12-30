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
    refused,  \* model whose refusal holds a queued opener; 0: none
    lost,     \* history: a turn that waited was closed with no word, by an end that was not its own
    wrong,    \* history: a prompt was written too early, or on another model than the one chosen
    stopped,  \* the person cancelled automatic work until they submit again
    wakePos,  \* position of bounded queue GoOn; 0: none
    openWake  \* the current opener is a synthetic recovery wake

vars == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, closing, spent, refused, lost, wrong, stopped, wakePos, openWake>>

CoreInit ==
    /\ phase = "none" /\ left = <<>> /\ told = FALSE /\ seen = FALSE /\ runs = 0 /\ asked = 0
    /\ chosen \in Models \cup {0} /\ used = 0 /\ turn = "none" /\ queue = 0 /\ prompts = 0 /\ spent = FALSE
    /\ closing = FALSE /\ refused = 0 /\ lost = FALSE /\ wrong = FALSE

Init == CoreInit /\ stopped = FALSE /\ wakePos = 0 /\ openWake = FALSE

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
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1 /\ refused' = 0
    /\ UNCHANGED <<chosen, lost>>
    /\ IF phase = "none" \/ (spent /\ turn = "none" /\ ~closing)
       THEN Begin /\ queue' = queue + 1 /\ UNCHANGED <<asked, turn, wrong>>
       ELSE IF phase = "ready" /\ turn = "none" /\ ~closing THEN Next1(queue + 1, runs)
       ELSE /\ queue' = queue + 1 /\ UNCHANGED <<asked, turn, wrong>>
            /\ IF phase = "ready" THEN UNCHANGED <<phase, left, told, seen, runs, used, spent>>
               ELSE Starts(phase, left, told, seen, runs)

Choose(m) ==
    /\ m # chosen /\ chosen' = m
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, used, turn, queue, prompts, spent, lost, wrong>>

Early ==  \* the prompt is written with the open (v2 before row 2.3, and before this start)
    IF queue > 0 THEN queue' = queue - 1 /\ turn' = "runs" /\ asked' = 0 /\ runs' = runs /\ Write(runs)
    ELSE UNCHANGED <<queue, turn, asked, runs, wrong>>

\* Initialize and account replies advance while the refused selection holds the settings drain.
Takes(heldSettings) ==
    /\ phase \in {"initialize", "account", "usage"}
    /\ UNCHANGED <<chosen, prompts, lost>>
    /\ IF Fault = "early" /\ phase = "usage"
       THEN phase' = "open" /\ UNCHANGED <<left, told, seen, used, spent>> /\ Early
       ELSE /\ LET nextPhase == CASE phase = "initialize" -> "account" [] phase = "account" -> "usage"
                                      [] OTHER -> "open"
               IN IF heldSettings /\ nextPhase # "open"
                  THEN /\ phase' = nextPhase /\ told' = (told \/ phase = "initialize")
                       /\ UNCHANGED <<left, seen, runs, used, spent>>
                  ELSE Starts(nextPhase, left, told \/ phase = "initialize", seen, runs)
            /\ UNCHANGED <<asked, turn, queue, wrong>>

\* The open's answer: whether the session has nexus's approval mode, and whether it is on the model chosen.
Opens(mode, same) ==
    /\ phase = "open"
    /\ Starts("settle", (IF mode THEN <<>> ELSE <<"mode">>) \o (IF same \/ chosen = 0 THEN <<>> ELSE <<"model">>)
                        \o <<"view", "list">>, told, seen, chosen)
    /\ UNCHANGED <<asked, chosen, turn, queue, prompts, lost, wrong>>

HeldSelection == refused # 0 /\ chosen = refused

\* Completing the roster makes the host ready even when the refused selection still holds the queue.
FinishSettling ==
    IF HeldSelection
    THEN /\ phase' = "ready" /\ left' = <<>> /\ seen' = TRUE
         /\ turn' = "none" /\ asked' = 0
         /\ UNCHANGED <<queue, told, runs, used, spent, wrong>>
    ELSE Next1(queue, runs)

\* An answer to the one asked; c: how many children the roster holds that have not ended.
Settles(c) ==
    /\ phase = "settle"
    /\ (Head(left) # "list" => c = 0)
    /\ LET l == Tail(left) \o [i \in 1..c |-> "close"] IN
       /\ UNCHANGED <<chosen, prompts, lost>>
       /\ IF l = <<>> THEN FinishSettling
          ELSE Starts(phase, l, told, seen \/ Head(left) = "view", runs) /\ UNCHANGED <<asked, turn, queue, wrong>>

Refuses ==
    /\ phase \notin {"none", "ready"}
    /\ UNCHANGED <<chosen, prompts, lost>>
    /\ IF phase = "settle" /\ Head(left) \in {"list", "close"}
       THEN IF Tail(left) = <<>> THEN FinishSettling
            ELSE Starts(phase, Tail(left), told, seen, runs) /\ UNCHANGED <<asked, turn, queue, wrong>>
       ELSE /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
            /\ runs' = 0 /\ UNCHANGED <<asked, used, turn, queue, spent, wrong>>

\* The turn the person stopped is over: its host ends with it (end_stopped_driver), and what they typed since has another.
StoppedHostEnds ==
    /\ turn' = "none" /\ asked' = 0 /\ UNCHANGED <<queue, wrong>>
    /\ IF queue > 0 THEN Begin
       ELSE phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE /\ runs' = 0 /\ spent' = FALSE /\ UNCHANGED used
EndsStopped == turn = "dropped" /\ Fault # "keepshost"

ModelTaken ==
    /\ asked # 0
    /\ UNCHANGED <<chosen, prompts, lost>>
    /\ IF turn = "waits" THEN UNCHANGED <<phase, left, told, seen, used, queue, spent>> /\ Send(runs)
       ELSE IF EndsStopped THEN StoppedHostEnds
       ELSE Next1(queue, runs)

\* A matched error returns the open prompt and keeps the same model from draining it on every poll.
KeepDeferred == IF Fault = "dropdeferred" THEN queue ELSE queue + 1

ModelRefused(retain) ==
    /\ asked # 0 /\ UNCHANGED <<chosen, prompts>>
    /\ IF retain
       THEN /\ refused' = asked /\ lost' = (lost \/ KeepDeferred # queue + 1)
            /\ IF chosen # asked THEN Next1(KeepDeferred, 0)
               ELSE /\ turn' = "none" /\ asked' = 0 /\ runs' = 0 /\ queue' = KeepDeferred
                    /\ UNCHANGED <<phase, left, told, seen, used, spent, wrong>>
       ELSE (IF EndsStopped THEN StoppedHostEnds ELSE Next1(queue, 0)) /\ UNCHANGED <<refused, lost>>

\* During close the old host stays in place, but no queued person prompt or recovery wake is left.
Stop ==
    /\ (closing \/ turn \in {"waits", "dropped"})
    /\ turn' = IF closing THEN "none" ELSE "dropped"
    /\ queue' = 0
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, prompts, spent, lost, wrong>>

TurnEnds == turn = "runs" /\ phase = "ready" /\ UNCHANGED <<chosen, prompts, lost>> /\ Next1(queue, runs)

\* 45 s without the answer: the host cannot take another turn. Recovery has its own delay.
ModelLate(retain) ==
    /\ asked # 0
    /\ UNCHANGED <<chosen, prompts>>
    /\ IF EndsStopped THEN StoppedHostEnds
       ELSE /\ asked' = 0 /\ turn' = "none" /\ UNCHANGED wrong
            /\ queue' = (IF retain THEN KeepDeferred ELSE queue)
            /\ IF ~retain /\ queue > 0 THEN Begin
               ELSE spent' = TRUE /\ runs' = 0 /\ UNCHANGED <<phase, left, told, seen, used>>
    /\ lost' = (lost \/ (retain /\ queue' # queue + 1))

\* A poll can release the queued head after a model change or once timeout recovery is due.
PollRetained(recoveryDue) ==
    IF phase = "ready" /\ turn = "none" /\ ~closing /\ queue > 0 /\ (spent \/ refused # 0)
    THEN /\ UNCHANGED <<chosen, prompts, lost>>
         /\ IF spent /\ recoveryDue
            THEN Begin /\ UNCHANGED <<asked, turn, queue, wrong>>
            ELSE IF ~spent /\ chosen # refused THEN Next1(queue, runs)
                 ELSE UNCHANGED <<phase, left, told, seen, runs, asked, used, turn, queue, spent, wrong>>
    ELSE UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong>>

\* The end of a turn that is not the open one, which has not begun in Muse.
Stray ==
    /\ turn \in {"waits", "dropped"}
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, queue, prompts, spent, wrong>>
    /\ IF Fault = "stray" THEN turn' = "none" /\ lost' = TRUE ELSE UNCHANGED <<turn, lost>>

\* The host exits. An idle host can be replaced for waiting work in the same poll.
Exits(restarts, retain) ==
    /\ phase # "none" /\ asked' = 0 /\ turn' = "none" /\ closing' = FALSE
    /\ queue' = (IF retain THEN KeepDeferred ELSE queue)
    /\ lost' = (lost \/ (retain /\ queue' # queue + 1))
    /\ UNCHANGED <<chosen, prompts, wrong>>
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
FinishClose(restarts) == closing /\ Fault # "stuckclose" /\ Exits(restarts, FALSE)

RetainsOpener == turn = "waits" /\ ~openWake
Opened == turn' \in {"waits", "runs"}

\* A returned person prompt shifts any queued wake. Only opening that wake consumes its marker.
CarryWake(tookHead, prependedPerson) ==
    LET pos == IF wakePos > 0 /\ prependedPerson THEN wakePos + 1 ELSE wakePos IN
    /\ wakePos' = (IF tookHead /\ pos > 0 THEN pos - 1 ELSE pos)
    /\ openWake' = (IF tookHead THEN pos = 1 ELSE turn' # "none" /\ openWake)

Ordinary ==
    /\ UNCHANGED closing
    /\ \/ /\ queue + (IF RetainsOpener THEN 1 ELSE 0) < MaxPrompts
          /\ Submit /\ stopped' = FALSE /\ CarryWake(turn = "none" /\ Opened, FALSE)
       \/ Stop /\ stopped' = TRUE /\ wakePos' = 0 /\ UNCHANGED <<openWake, refused>>
       \/ /\ ~closing /\ UNCHANGED stopped
          /\ ModelRefused(RetainsOpener)
          /\ CarryWake(Opened, RetainsOpener /\ Fault # "dropdeferred")
       \/ /\ UNCHANGED <<stopped, refused>>
          /\ \/ \E m \in Models \cup {0} : Choose(m)
             \/ /\ ~closing
                /\ \/ Takes(HeldSelection) \/ Refuses \/ ModelTaken \/ TurnEnds \/ Stray
                   \/ ~stopped /\ PollRetained(TRUE)
                   \/ \E a, b \in BOOLEAN : Opens(a, b)
                   \/ \E c \in 0..MaxChildren : Settles(c)
          /\ CarryWake(Opened /\ queue' < queue, FALSE)
       \/ /\ ~closing /\ UNCHANGED <<stopped, refused>>
          /\ ModelLate(RetainsOpener)
          /\ CarryWake(FALSE, RetainsOpener /\ Fault # "dropdeferred")

CompleteClose ==
    /\ UNCHANGED <<stopped, wakePos, openWake, refused>>
    /\ \/ FinishClose(FALSE)
       \/ ~stopped /\ ~HeldSelection /\ queue > 0 /\ FinishClose(TRUE)

RecoverLiveHost ==
    /\ ~(spent /\ queue > 0)
    /\ IF wakePos = 1 /\ Fault # "duplicatewake"
       THEN QueueRecovery(queue)
       ELSE /\ wakePos = 0 \/ Fault = "duplicatewake"
            /\ queue < MaxPrompts /\ QueueRecovery(queue + 1)

RecoverWork ==
    /\ ~stopped /\ ~HeldSelection
    /\ UNCHANGED <<stopped, refused, openWake>>
    /\ wakePos' = 1
    /\ \/ RecoverLiveHost
       \/ wakePos = 0 /\ queue < MaxPrompts
          /\ UNCHANGED closing /\ (\E restarts \in BOOLEAN : ExitPoll(restarts, queue + 1))

Next ==
    \/ Ordinary
    \/ CompleteClose
    \/ RecoverWork
    \/ /\ ~closing /\ UNCHANGED <<stopped, refused>>
       /\ Exits(FALSE, RetainsOpener)
       /\ CarryWake(FALSE, RetainsOpener /\ Fault # "dropdeferred")
    \/ /\ ~stopped /\ ~closing /\ ~HeldSelection /\ UNCHANGED <<stopped, wakePos, openWake, refused>>
       /\ \/ Exits(TRUE, FALSE)
          \/ UNCHANGED closing /\ ExitPoll(TRUE, queue)

\* Eventual completion is conditional on fair close polling. TLC here proves neither the 2 s deadline
\* nor a requirement to start a replacement. The clocked trace checks the implementation's grace.
Spec == Init /\ [][Next]_vars /\ WF_vars(CompleteClose)

ClosingProgress == closing ~> ~closing

\* An already queued GoOn can survive a recovery close without adding another.
DedupEntry ==
    /\ phase = "ready" /\ left = <<>> /\ told = TRUE /\ seen = TRUE
    /\ runs = 0 /\ asked = 0 /\ chosen = 0 /\ used = 0 /\ turn = "none"
    /\ queue = 1 /\ prompts = 1 /\ closing = FALSE /\ spent = FALSE
    /\ lost = FALSE /\ wrong = FALSE /\ stopped = FALSE /\ refused = 0
    /\ wakePos = 1 /\ openWake = FALSE

DedupSpec == DedupEntry /\ [][RecoverWork]_vars
DedupCanClose == ~closing => ENABLED RecoverWork
DedupQueueKept == queue = 1 /\ wakePos = 1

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
NothingStuck == queue > 0 => phase # "ready" \/ turn # "none" \/ closing \/ refused # 0 \/ spent
CloseHasWork == closing => phase = "ready" /\ turn = "none" /\ asked = 0 /\ (queue > 0 \/ stopped)
\* A host that did not answer has no turn.
SpentHasNoTurn == spent => turn = "none" /\ asked = 0
\* No host stays up for a stopped AI once its turn is over: what Muse would do by itself ends with it.
StopEndsHost == stopped /\ phase = "ready" => turn = "dropped" \/ closing
StoppedDoesNotRestart == stopped => phase \in {"none", "ready"} /\ queue = 0
QueuedWakeHasPrompt == wakePos \in 0..queue
WaitsForAnAnswer == turn \in {"waits", "dropped"} <=> asked # 0
=============================================================================
