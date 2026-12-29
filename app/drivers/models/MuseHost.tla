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
(* what is told to the AI of a turn its host's end cut.
(*                                                                         *)
(* The turn/start the open turn is written as can be refused when Muse's   *)
(* sub-agents fill her command slots (muse_admission.h): it waits and is  *)
(* sent again with a new commandId until admitted, never an error. astate  *)
(* is that wait: "none", "sent" (out, unanswered), "wait" (refused, due), *)
(* "took" (admitted). A refused start is NOT BEGUN: while it is sent or   *)
(* waiting, a turn Muse begins itself ends nothing of the open turn       *)
(* (OwnEnds). A /stop or a clear ends the waiting (Stop, StopNow); so does *)
(* the host's death (Exits). An account change carries it instead (v1      *)
(* setAccount sends nothing: AccountKept), and so does a handover         *)
(* (Handover). A command taken is never sent twice (TakenOnce); no wait   *)
(* outlives its turn (NoOrphanWait) or, dropped by a handover, is silently *)
(* lost (WaitKept). twice/dropped are histories of those two faults;      *)
(* wordy records a refusal classified by its words alone (in-words).      *)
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
    turn,     \* "none"; "waits": for session/setModel; "dropped": stopped while admitted, still open; "runs"
    astate,  \* the turn/start wait: "none", "sent", "wait", "took"
    twice,   \* history: a taken command was sent again (Fault "retake" only)
    dropped, \* history: a handover dropped the wait (Fault "drop" only)
    wordy,   \* history: a refusal classified by its words alone
    queue,    \* prompts that wait
    prompts,  \* history: prompts given
    spent,    \* the host let a session/setModel's 45 s pass: the next turn starts another
    lost,     \* history: a turn that waited was closed with no word, by an end that was not its own
    wrong     \* history: a prompt was written too early, or on another model than the one chosen

vars == <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong,
            astate, twice, dropped, wordy>>

Init ==
    /\ phase = "none" /\ left = <<>> /\ told = FALSE /\ seen = FALSE /\ runs = 0 /\ asked = 0
    /\ chosen \in Models \cup {0} /\ used = 0 /\ turn = "none" /\ queue = 0 /\ prompts = 0 /\ spent = FALSE
    /\ lost = FALSE /\ wrong = FALSE
    /\ astate = "none" /\ twice = FALSE /\ dropped = FALSE /\ wordy = FALSE

\* A prompt's line is written to the host now, which runs model r.
Write(r) == wrong' = (wrong \/ phase' # "ready" \/ ~told' \/ ~seen' \/ (chosen # 0 /\ r # chosen))

Begin == /\ phase' = "initialize" /\ told' = FALSE /\ seen' = FALSE /\ left' = <<>> /\ spent' = FALSE
         /\ used' = chosen /\ runs' = 0
         /\ UNCHANGED <<astate, twice, dropped, wordy>>

\* The open turn's prompt goes, or the model goes ahead of it; the host runs r.
Send(r) ==
    IF chosen # 0 /\ chosen # r /\ Fault # "nomodel"
    THEN turn' = "waits" /\ asked' = chosen /\ runs' = chosen /\ UNCHANGED <<wrong, astate, twice, dropped, wordy>>
    ELSE turn' = "runs" /\ asked' = 0 /\ runs' = r /\ Write(r)

\* The host is ready and no turn is open: the first of q prompts goes, or the host is ended for a choice put back.
Next1(q, r) ==
    IF q = 0
    THEN /\ phase' = "ready" /\ left' = <<>> /\ told' = told /\ seen' = TRUE /\ queue' = 0
         /\ turn' = "none" /\ asked' = 0 /\ runs' = r /\ astate' = "none"
         /\ UNCHANGED <<used, spent, wrong, twice, dropped, wordy>>
    ELSE IF used # 0 /\ chosen = 0
    THEN Begin /\ queue' = q /\ turn' = "none" /\ asked' = 0 /\ astate' = "none"
         /\ UNCHANGED <<wrong, twice, dropped, wordy>>
    ELSE /\ phase' = "ready" /\ left' = <<>> /\ told' = told /\ seen' = TRUE /\ queue' = q - 1
         /\ used' = chosen /\ astate' = "none" /\ UNCHANGED <<spent, twice, dropped, wordy>> /\ Send(r)

\* A host goes on with its start, a prompt waiting: to p with l left to ask, or it is ended for a choice put back.
Starts(p, l, t, s, r) ==
    IF used # 0 /\ chosen = 0 THEN Begin
    ELSE phase' = p /\ left' = l /\ told' = t /\ seen' = s /\ runs' = r /\ used' = chosen /\ UNCHANGED <<spent, astate, twice, dropped, wordy>>

Submit ==
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1
    /\ UNCHANGED <<chosen, lost, astate, twice, dropped, wordy>>
    /\ IF phase = "none" \/ (spent /\ turn = "none")
       THEN Begin /\ queue' = queue + 1 /\ UNCHANGED <<asked, turn, wrong, astate, twice, dropped, wordy>>
       ELSE IF phase = "ready" /\ turn = "none" THEN Next1(1, runs)
       ELSE /\ queue' = queue + 1 /\ UNCHANGED <<asked, turn, wrong, astate, twice, dropped, wordy>>
            /\ IF phase = "ready" THEN UNCHANGED <<phase, left, told, seen, runs, used, spent, astate, twice, dropped, wordy>>
               ELSE Starts(phase, left, told, seen, runs)

Choose(m) ==
    /\ m # chosen /\ chosen' = m
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, used, turn, queue, prompts, spent, lost, wrong, astate, twice, dropped, wordy>>

Early ==  \* the prompt is written with the open (v2 before row 2.3, and before this start)
    IF queue > 0 THEN queue' = queue - 1 /\ turn' = "runs" /\ asked' = 0 /\ runs' = runs /\ Write(runs)
    ELSE UNCHANGED <<queue, turn, asked, runs, wrong, astate, twice, dropped, wordy>>

Takes ==
    /\ phase \in {"initialize", "account", "usage"}
    /\ UNCHANGED <<chosen, prompts, lost, astate, twice, dropped, wordy>>
    /\ IF Fault = "early" /\ phase = "usage"
       THEN phase' = "open" /\ UNCHANGED <<left, told, seen, used, spent, astate, twice, dropped, wordy>> /\ Early
       ELSE /\ Starts(CASE phase = "initialize" -> "account" [] phase = "account" -> "usage" [] OTHER -> "open",
                      left, told \/ phase = "initialize", seen, runs)
            /\ UNCHANGED <<asked, turn, queue, wrong, astate, twice, dropped, wordy>>

\* The open's answer: whether the session has nexus's approval mode, and whether it is on the model chosen.
Opens(mode, same) ==
    /\ phase = "open"
    /\ Starts("settle", (IF mode THEN <<>> ELSE <<"mode">>) \o (IF same \/ chosen = 0 THEN <<>> ELSE <<"model">>)
                        \o <<"view", "list">>, told, seen, chosen)
    /\ UNCHANGED <<asked, chosen, turn, queue, prompts, lost, wrong, astate, twice, dropped, wordy>>

\* An answer to the one asked; c: how many children the roster holds that have not ended.
Settles(c) ==
    /\ phase = "settle"
    /\ (Head(left) # "list" => c = 0)
    /\ LET l == Tail(left) \o [i \in 1..c |-> "close"] IN
       /\ UNCHANGED <<chosen, prompts, lost, astate, twice, dropped, wordy>>
       /\ IF l = <<>> THEN Next1(queue, runs)
          ELSE Starts(phase, l, told, seen \/ Head(left) = "view", runs) /\ UNCHANGED <<asked, turn, queue, wrong, astate, twice, dropped, wordy>>

Refuses ==
    /\ phase \notin {"none", "ready"}
    /\ UNCHANGED <<chosen, prompts, lost, astate, twice, dropped, wordy>>
    /\ IF phase = "settle" /\ Head(left) \in {"list", "close"}
       THEN IF Tail(left) = <<>> THEN Next1(queue, runs)
            ELSE Starts(phase, Tail(left), told, seen, runs) /\ UNCHANGED <<asked, turn, queue, wrong, astate, twice, dropped, wordy>>
       ELSE /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
            /\ runs' = 0 /\ UNCHANGED <<asked, used, turn, queue, spent, wrong, astate, twice, dropped, wordy>>

ModelTaken ==
    /\ asked # 0
    /\ UNCHANGED <<chosen, prompts, lost, astate, twice, dropped, wordy>>
    /\ IF turn = "waits" THEN UNCHANGED <<phase, left, told, seen, used, queue, spent, astate, twice, dropped, wordy>> /\ Send(runs)
       ELSE Next1(queue, runs)

\* The turn fails, or was stopped; what waits asks again.
ModelRefused == asked # 0 /\ UNCHANGED <<chosen, prompts, lost, astate, twice, dropped, wordy>> /\ Next1(queue, 0)

\* A /stop or a clear ends the waiting. A turn that has not begun in Muse (its start refused or still
\* unanswered) ends now, writing no interrupt; an admitted turn stops as any stopped one does; a turn that waits
\* for the model stops open, as before. Under Fault "linger" the wait stands past the end, which NoOrphanWait
\* forbids. (Stop is the clear path, blank_slate; StopNow the /stop API, which keeps what is queued.)
ClearOrLinger == IF Fault = "linger" THEN UNCHANGED astate ELSE astate' = "none"
StopEnd ==
    \/ /\ turn \in {"waits", "dropped"} /\ turn' = "none" /\ ClearOrLinger
    \/ /\ turn = "runs" /\ astate \in {"sent", "wait"} /\ turn' = "none" /\ ClearOrLinger
    \/ /\ turn = "runs" /\ astate = "none" /\ turn' = "none" /\ ClearOrLinger
    \/ /\ turn = "runs" /\ astate = "took" /\ turn' = "dropped" /\ ClearOrLinger
Stop ==
    /\ StopEnd /\ queue' = 0
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, prompts, spent, lost, wrong, twice, dropped, wordy>>
StopNow ==
    /\ StopEnd
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, queue, prompts, spent, lost, wrong, twice, dropped, wordy>>

TurnEnds == turn \in {"runs", "dropped"} /\ phase = "ready" /\ UNCHANGED <<chosen, prompts, lost, astate, twice, dropped, wordy>> /\ Next1(queue, runs)

\* 45 s without the answer: the turn fails, or was stopped, and what waits goes to a new host.
ModelLate ==
    /\ asked # 0 /\ asked' = 0 /\ turn' = "none" /\ astate' = "none"
    /\ UNCHANGED <<chosen, prompts, queue, lost, wrong, twice, dropped, wordy>>
    /\ IF queue > 0 THEN Begin ELSE spent' = TRUE /\ runs' = 0 /\ UNCHANGED <<phase, left, told, seen, used, astate, twice, dropped, wordy>>

\* The end of a turn that is not the open one, which has not begun in Muse.
Stray ==
    /\ turn \in {"waits", "dropped"}
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, queue, prompts, spent, wrong, astate, twice, dropped, wordy>>
    /\ IF Fault = "stray" THEN turn' = "none" /\ lost' = TRUE ELSE UNCHANGED <<turn, lost, astate, twice, dropped, wordy>>

\* The host exits. An idle host can be replaced for waiting work in the same poll.
Exits(restarts) ==
    /\ phase # "none" /\ asked' = 0 /\ turn' = "none"
    /\ IF Fault = "linger" THEN UNCHANGED astate ELSE astate' = "none"
    /\ UNCHANGED <<chosen, queue, prompts, lost, wrong, twice, dropped, wordy>>
    /\ IF restarts
       THEN /\ phase = "ready" /\ turn = "none" /\ queue > 0 /\ Begin
       ELSE /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
            /\ runs' = 0 /\ spent' = FALSE /\ UNCHANGED <<used, astate, twice, dropped, wordy>>

\* A due recovery can queue GoOn on a live idle host and wait for its exit.
QueueRecovery(q) ==
    /\ phase = "ready" /\ turn = "none" /\ queue' = q
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, prompts, spent, lost, wrong, astate, twice, dropped, wordy>>

\* A later poll can start the replacement once the old host is gone and its work may run.
ExitPoll(restarts, q) ==
    /\ phase = "none" /\ queue' = q
    /\ IF restarts THEN q > 0 /\ Begin ELSE UNCHANGED <<phase, left, told, seen, runs, used, spent, astate, twice, dropped, wordy>>
    /\ UNCHANGED <<asked, chosen, turn, prompts, lost, wrong, astate, twice, dropped, wordy>>

\* The open turn's turn/start is written: a new command, never one taken before. The walk observes the write
\* (sendstart); a new turn after a taken one is a new command too.
SendStart ==
    /\ turn \in {"runs", "waits"} /\ astate \in {"none", "took"} /\ astate' = "sent"
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, twice, dropped, wordy>>

\* Muse refuses the start for full command slots: it waits and is sent again, never an error. w: refused by its
\* words alone (in-words), as well as by kind or code. A second refusal while waiting waits on.
StartBusy(w) ==
    /\ turn \in {"runs", "waits"} /\ astate \in {"none", "sent", "wait"} /\ astate' = "wait"
    /\ wordy' = wordy \/ w
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, twice, dropped>>

\* The wait is due: sent again, with a new commandId. Under Fault "retake" a taken command is sent again instead,
\* which TakenOnce forbids.
StartResent ==
    \/ /\ turn \in {"runs", "waits"} /\ astate = "wait" /\ astate' = "sent"
       /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, twice, dropped, wordy>>
    \/ /\ Fault = "retake" /\ astate = "took" /\ twice' = TRUE
       /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, astate, dropped, wordy>>

\* The start is admitted: the turn has begun in Muse.
StartTook ==
    /\ turn \in {"runs", "waits"} /\ astate \in {"none", "sent", "wait"} /\ astate' = "took"
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, twice, dropped, wordy>>

\* A turn Muse begins itself ends while the start is refused or unanswered: not begun, so none of the open turn's.
\* Under Fault "own" it closes the waiting turn with no word, which WaitingTurnKept forbids.
OwnEnds ==
    /\ IF Fault = "own" THEN turn' = "none" /\ lost' = TRUE ELSE UNCHANGED <<turn, lost>>
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, queue, prompts, spent, wrong, astate, twice, dropped, wordy>>

\* A handover carries the wait: the successor resends what waits, retargeted at its own driver number. Under Fault
\* "drop" the wait is dropped instead, which WaitKept forbids.
Handover ==
    /\ IF Fault = "drop" THEN astate' = "none" /\ dropped' = TRUE ELSE UNCHANGED <<astate, dropped>>
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, used, turn, queue, prompts, spent, lost, wrong, twice, wordy>>

\* An account change carries the wait: v1's setAccount sends nothing, and the resend still goes to the running
\* driver under its old launch; the new account applies at the next turn open.
AccountKept == UNCHANGED vars

Next == \/ Submit \/ Takes \/ Refuses \/ ModelTaken \/ ModelRefused \/ ModelLate \/ Stop \/ StopNow \/ TurnEnds
        \/ SendStart \/ (\E w \in BOOLEAN : StartBusy(w)) \/ StartResent \/ StartTook \/ OwnEnds \/ Handover \/ AccountKept
        \/ Stray
        \/ \E restarts \in BOOLEAN : Exits(restarts)
        \/ ExitPoll(TRUE, queue)
        \/ \E m \in Models \cup {0} : Choose(m)
        \/ \E a, b \in BOOLEAN : Opens(a, b)
        \/ \E c \in 0..MaxChildren : Settles(c)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"none", "initialize", "account", "usage", "open", "settle", "ready"}
    /\ turn \in {"none", "waits", "dropped", "runs"} /\ queue \in 0..MaxPrompts
    /\ astate \in {"none", "sent", "wait", "took"}
    /\ twice \in BOOLEAN /\ dropped \in BOOLEAN /\ wordy \in BOOLEAN

\* A prompt goes only to a host that is ready, told, read, and on the model chosen for the session.
PromptInPlace == ~wrong
\* A turn that waits for the model is closed by that answer, its time, or the host's end.
WaitingTurnKept == ~lost
\* The host is ready only when nothing is left to ask.
ReadyIsSettled == phase = "ready" => left = <<>> /\ told /\ seen
\* A prompt that waits has a host on its way or a turn ahead of it.
NothingStuck == queue > 0 => phase # "ready" \/ turn # "none"
\* A host that did not answer has no turn.
SpentHasNoTurn == spent => turn = "none" /\ queue = 0
WaitsForAnAnswer == turn \in {"waits", "dropped"} <=> asked # 0
\* A command taken is never sent twice (the resend mints a new commandId; Fault "retake" reuses the taken one).
TakenOnce == ~twice
\* No wait is silently lost (Fault "drop" drops the handover's wait instead of carrying it).
WaitKept == ~dropped
\* No wait outlives its turn: every end of the turn clears it, and only an end does.
NoOrphanWait == astate = "wait" => turn \in {"runs", "waits"}
=============================================================================
