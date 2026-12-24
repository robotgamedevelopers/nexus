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
(* needs it waits for the answer.                                          *)
(*                                                                         *)
(* Kept out: a turn Muse begins itself (HarnessOwnTurn.tla), the account   *)
(* hold after a refused check (AppDriversSignIn.tla), 45 s without an      *)
(* answer (a refusal here).                                                *)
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
    wrong     \* history: a prompt was written too early, or on another model than the one chosen

vars == <<phase, left, told, seen, runs, asked, chosen, turn, queue, prompts, wrong>>

Init ==
    /\ phase = "none" /\ left = <<>> /\ told = FALSE /\ seen = FALSE /\ runs = 0 /\ asked = 0
    /\ chosen \in Models \cup {0} /\ turn = "none" /\ queue = 0 /\ prompts = 0 /\ wrong = FALSE

\* A prompt's line is written to the host now, which runs model r.
Write(r) == wrong' = (wrong \/ phase' # "ready" \/ ~told' \/ ~seen' \/ (chosen # 0 /\ r # chosen))

\* The prompt goes, or the model goes ahead of it.
Send ==
    IF chosen # 0 /\ chosen # runs /\ Fault # "nomodel"
    THEN turn' = "waits" /\ asked' = chosen /\ runs' = chosen /\ UNCHANGED wrong
    ELSE turn' = "runs" /\ asked' = 0 /\ UNCHANGED runs /\ Write(runs)

Begin == phase' = "initialize" /\ told' = FALSE /\ seen' = FALSE /\ left' = <<>>

Submit ==
    /\ prompts < MaxPrompts /\ prompts' = prompts + 1
    /\ UNCHANGED chosen
    /\ IF phase = "none"
       THEN Begin /\ queue' = queue + 1 /\ UNCHANGED <<runs, asked, turn, wrong>>
       ELSE IF phase = "ready" /\ turn = "none"
       THEN UNCHANGED <<phase, left, told, seen, queue>> /\ Send
       ELSE /\ queue' = queue + 1
            /\ UNCHANGED <<phase, left, told, seen, runs, asked, turn, wrong>>

Choose(m) ==
    /\ m # chosen /\ chosen' = m
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, turn, queue, prompts, wrong>>

\* What waits goes, at the host's readiness or a turn's end.
Drain == IF queue > 0 THEN queue' = queue - 1 /\ Send ELSE queue' = 0 /\ turn' = "none" /\ asked' = 0 /\ UNCHANGED <<runs, wrong>>

Early ==  \* the prompt is written with the open (v2 before row 2.3, and before this start)
    IF queue > 0 THEN queue' = queue - 1 /\ turn' = "runs" /\ asked' = 0 /\ UNCHANGED runs /\ Write(runs)
    ELSE UNCHANGED <<queue, turn, asked, runs, wrong>>

Takes ==
    /\ phase \in {"initialize", "account", "usage"}
    /\ phase' = (CASE phase = "initialize" -> "account" [] phase = "account" -> "usage" [] OTHER -> "open")
    /\ told' = (told \/ phase = "initialize")
    /\ UNCHANGED <<left, seen, chosen, prompts>>
    /\ IF Fault = "early" /\ phase = "usage" THEN Early ELSE UNCHANGED <<runs, asked, turn, queue, wrong>>

\* The open's answer: whether the session has nexus's approval mode, and whether it is on the model chosen.
Opens(mode, same) ==
    /\ phase = "open" /\ phase' = "settle"
    /\ left' = (IF mode THEN <<>> ELSE <<"mode">>) \o (IF same \/ chosen = 0 THEN <<>> ELSE <<"model">>)
               \o <<"view", "list">>
    /\ runs' = chosen
    /\ UNCHANGED <<told, seen, asked, chosen, turn, queue, prompts, wrong>>

\* An answer to the one asked; c: how many children the roster holds that have not ended.
Settles(c) ==
    /\ phase = "settle"
    /\ (Head(left) # "list" => c = 0)
    /\ LET l == Tail(left) \o [i \in 1..c |-> "close"] IN
       /\ left' = l /\ seen' = (seen \/ Head(left) = "view")
       /\ UNCHANGED <<told, chosen, prompts>>
       /\ IF l = <<>> THEN phase' = "ready" /\ Drain
          ELSE UNCHANGED <<phase, runs, asked, turn, queue, wrong>>

Refuses ==
    /\ phase \notin {"none", "ready"}
    /\ UNCHANGED <<chosen, prompts>>
    /\ IF phase = "settle" /\ Head(left) \in {"list", "close"}
       THEN /\ left' = Tail(left) /\ UNCHANGED <<told, seen>>
            /\ IF Tail(left) = <<>> THEN phase' = "ready" /\ Drain
               ELSE UNCHANGED <<phase, runs, asked, turn, queue, wrong>>
       ELSE /\ phase' = "none" /\ left' = <<>> /\ told' = FALSE /\ seen' = FALSE
            /\ runs' = 0 /\ UNCHANGED <<asked, turn, queue, wrong>>

ModelTaken ==
    /\ asked # 0
    /\ UNCHANGED <<phase, left, told, seen, chosen, prompts>>
    /\ IF turn = "waits" THEN Send /\ UNCHANGED queue ELSE Drain

ModelRefused ==
    /\ asked # 0
    /\ UNCHANGED <<phase, left, told, seen, chosen, prompts>>
    \* The turn fails, or was stopped; what waits asks again.
    /\ IF queue > 0
       THEN /\ queue' = queue - 1
            /\ IF chosen # 0 THEN turn' = "waits" /\ asked' = chosen /\ runs' = chosen /\ UNCHANGED wrong
               ELSE turn' = "runs" /\ asked' = 0 /\ runs' = 0 /\ Write(0)
       ELSE turn' = "none" /\ asked' = 0 /\ runs' = 0 /\ UNCHANGED <<queue, wrong>>

\* The person stops a turn whose prompt has not gone, or what has been queued behind one already stopped.
Stop ==
    /\ turn \in {"waits", "dropped"} /\ turn' = "dropped" /\ queue' = 0
    /\ UNCHANGED <<phase, left, told, seen, runs, asked, chosen, prompts, wrong>>

TurnEnds ==
    /\ turn = "runs" /\ phase = "ready"
    /\ UNCHANGED <<phase, left, told, seen, chosen, prompts>> /\ Drain

Next == \/ Submit \/ Takes \/ Refuses \/ ModelTaken \/ ModelRefused \/ Stop \/ TurnEnds
        \/ \E m \in Models \cup {0} : Choose(m)
        \/ \E a, b \in BOOLEAN : Opens(a, b)
        \/ \E c \in 0..MaxChildren : Settles(c)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"none", "initialize", "account", "usage", "open", "settle", "ready"}
    /\ turn \in {"none", "waits", "dropped", "runs"} /\ queue \in 0..MaxPrompts

\* A prompt goes only to a host that is ready, told, read, and on the model chosen for the session.
PromptInPlace == ~wrong
\* The host is ready only when nothing is left to ask.
ReadyIsSettled == phase = "ready" => left = <<>> /\ told /\ seen
\* A prompt that waits has a host on its way or a turn ahead of it.
NothingStuck == queue > 0 => phase \notin {"ready"} \/ turn # "none"
WaitsForAnAnswer == turn \in {"waits", "dropped"} <=> asked # 0
=============================================================================
