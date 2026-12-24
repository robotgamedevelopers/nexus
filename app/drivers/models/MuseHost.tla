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
(* ends it. A host that did not answer is not used again.                  *)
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
    turn,     \* "none"; "waits": for session/setModel; "dropped": stopped while it waited; "runs"
    queue,    \* prompts that wait
    prompts,  \* history: prompts given
    spent,    \* the host let a session/setModel's 45 s pass: the next turn starts another
    lost,     \* history: a turn that waited was closed with no word, by an end that was not its own
    wrong     \* history: a prompt was written too early, or on another model than the one chosen

vars == <<phase, left, told, seen, runs, asked, chosen, turn, queue, prompts, spent, lost, wrong>>

Init ==
    /\ phase = "none" /\ left = <<>> /\ told = FALSE /\ seen = FALSE /\ runs = 0 /\ asked = 0
    /\ chosen \in Models \cup {0} /\ turn = "none" /\ queue = 0 /\ prompts = 0 /\ spent = FALSE
    /\ lost = FALSE /\ wrong = FALSE

\* A prompt's line is written to the host now, which runs model r.
Write(r) == wrong' = (wrong \/ phase' # "ready" \/ ~told' \/ ~seen' \/ (chosen # 0 /\ r # chosen))

\* The prompt goes, or the model goes ahead of it.
Send ==
    IF chosen # 0 /\ chosen # runs /\ Fault # "nomodel"
    THEN turn' = "waits" /\ asked' = chosen /\ runs' = chosen /\ UNCHANGED wrong
    ELSE turn' = "runs" /\ asked' = 0 /\ UNCHANGED runs /\ Write(runs)

Begin == phase' = "initialize" /\ told' = FALSE /\ seen' = FALSE /\ left' = <<>> /\ spent' = FALSE

Submit ==
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1
    /\ UNCHANGED <<chosen, lost>>
    /\ IF phase = "none" \/ (spent /\ turn = "none")
       THEN Begin /\ queue' = queue + 1 /\ runs' = 0 /\ UNCHANGED <<asked, turn, wrong>>
       ELSE IF phase = "ready" /\ turn = "none"
       THEN UNCHANGED <<phase, left, told, seen, queue, spent>> /\ Send
       ELSE /\ queue' = queue + 1
            /\ UNCHANGED <<phase, left, told, seen, runs, asked, turn, spent, wrong>>

Choose(m) ==
    /\ m # chosen /\ chosen' = m
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, turn, queue, prompts, spent, lost, wrong>>

\* What waits goes, at the host's readiness or a turn's end.
Drain == IF queue > 0 THEN queue' = queue - 1 /\ Send ELSE queue' = 0 /\ turn' = "none" /\ asked' = 0 /\ UNCHANGED <<runs, wrong>>

Early ==  \* the prompt is written with the open (v2 before row 2.3, and before this start)
    IF queue > 0 THEN queue' = queue - 1 /\ turn' = "runs" /\ asked' = 0 /\ UNCHANGED runs /\ Write(runs)
    ELSE UNCHANGED <<queue, turn, asked, runs, wrong>>

Takes ==
    /\ phase \in {"initialize", "account", "usage"}
    /\ phase' = (CASE phase = "initialize" -> "account" [] phase = "account" -> "usage" [] OTHER -> "open")
    /\ told' = (told \/ phase = "initialize")
    /\ UNCHANGED <<left, seen, chosen, prompts, spent, lost>>
    /\ IF Fault = "early" /\ phase = "usage" THEN Early ELSE UNCHANGED <<runs, asked, turn, queue, wrong>>

\* The open's answer: whether the session has nexus's approval mode, and whether it is on the model chosen.
Opens(mode, same) ==
    /\ phase = "open" /\ phase' = "settle"
    /\ left' = (IF mode THEN <<>> ELSE <<"mode">>) \o (IF same \/ chosen = 0 THEN <<>> ELSE <<"model">>)
               \o <<"view", "list">>
    /\ runs' = chosen
    /\ UNCHANGED <<told, seen, asked, chosen, turn, queue, prompts, spent, lost, wrong>>

\* An answer to the one asked; c: how many children the roster holds that have not ended.
Settles(c) ==
    /\ phase = "settle"
    /\ (Head(left) # "list" => c = 0)
    /\ LET l == Tail(left) \o [i \in 1..c |-> "close"] IN
       /\ left' = l /\ seen' = (seen \/ Head(left) = "view")
       /\ UNCHANGED <<told, chosen, prompts, spent, lost>>
       /\ IF l = <<>> THEN phase' = "ready" /\ Drain
          ELSE UNCHANGED <<phase, runs, asked, turn, queue, wrong>>

Refuses ==
    /\ phase \notin {"none", "ready"}
    /\ UNCHANGED <<chosen, prompts, spent, lost>>
    /\ IF phase = "settle" /\ Head(left) \in {"list", "close"}
       THEN /\ left' = Tail(left) /\ UNCHANGED <<told, seen>>
            /\ IF Tail(left) = <<>> THEN phase' = "ready" /\ Drain
               ELSE UNCHANGED <<phase, runs, asked, turn, queue, wrong>>
       ELSE /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
            /\ runs' = 0 /\ UNCHANGED <<asked, turn, queue, wrong>>

ModelTaken ==
    /\ asked # 0
    /\ UNCHANGED <<phase, left, told, seen, chosen, prompts, spent, lost>>
    /\ IF turn = "waits" THEN Send /\ UNCHANGED queue ELSE Drain

ModelRefused ==
    /\ asked # 0
    /\ UNCHANGED <<phase, left, told, seen, chosen, prompts, spent, lost>>
    \* The turn fails, or was stopped; what waits asks again.
    /\ IF queue > 0
       THEN /\ queue' = queue - 1
            /\ IF chosen # 0 THEN turn' = "waits" /\ asked' = chosen /\ runs' = chosen /\ UNCHANGED wrong
               ELSE turn' = "runs" /\ asked' = 0 /\ runs' = 0 /\ Write(0)
       ELSE turn' = "none" /\ asked' = 0 /\ runs' = 0 /\ UNCHANGED <<queue, wrong>>

\* The person stops a turn whose prompt has not gone, or what has been queued behind one already stopped.
Stop ==
    /\ turn \in {"waits", "dropped"} /\ turn' = "dropped" /\ queue' = 0
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, prompts, spent, lost, wrong>>

TurnEnds ==
    /\ turn = "runs" /\ phase = "ready"
    /\ UNCHANGED <<phase, left, told, seen, chosen, prompts, spent, lost>> /\ Drain

\* 45 s without the answer: the turn fails, or was stopped, and what waits goes to a new host.
ModelLate ==
    /\ asked # 0 /\ asked' = 0 /\ turn' = "none" /\ runs' = 0
    /\ UNCHANGED <<chosen, prompts, queue, lost, wrong>>
    /\ IF queue > 0 THEN Begin ELSE spent' = TRUE /\ UNCHANGED <<phase, left, told, seen>>

\* The end of a turn that is not the open one, which has not begun in Muse.
Stray ==
    /\ turn \in {"waits", "dropped"}
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, queue, prompts, spent, wrong>>
    /\ IF Fault = "stray" THEN turn' = "none" /\ lost' = TRUE ELSE UNCHANGED <<turn, lost>>

\* The host exits. A turn is cut, and what waits goes with the next prompt.
Exits ==
    /\ phase # "none" /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
    /\ runs' = 0 /\ asked' = 0 /\ turn' = "none" /\ spent' = FALSE
    /\ UNCHANGED <<chosen, queue, prompts, lost, wrong>>

Next == \/ Submit \/ Takes \/ Refuses \/ ModelTaken \/ ModelRefused \/ ModelLate \/ Stop \/ TurnEnds
        \/ Stray \/ Exits
        \/ \E m \in Models \cup {0} : Choose(m)
        \/ \E a, b \in BOOLEAN : Opens(a, b)
        \/ \E c \in 0..MaxChildren : Settles(c)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"none", "initialize", "account", "usage", "open", "settle", "ready"}
    /\ turn \in {"none", "waits", "dropped", "runs"} /\ queue \in 0..MaxPrompts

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
=============================================================================
