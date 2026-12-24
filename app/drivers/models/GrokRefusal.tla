----------------------------- MODULE GrokRefusal -----------------------------
(***************************************************************************)
(* A prompt Grok refuses with no reason, or for usage with no reset time   *)
(* (app/drivers/grok_billing.cpp): the refusal waits for one answer about  *)
(* the billing, which says whether the account is out, and is told then,   *)
(* or as it was when no answer comes in time.                              *)
(*                                                                         *)
(* The turn never stays open for good; the account is said to be out only  *)
(* on an answer to this refusal's question, never on an earlier one, since *)
(* the period may have ended meanwhile; and a late answer settles nothing. *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxTurns, Wait, Fault

VARIABLES
    out,       \* the provider: the included credits are used up
    turn,      \* the open turn, 0 when none
    turns,     \* turns opened
    waiting,   \* the open turn's prompt was refused, and the refusal waits
    waited,    \* ticks since
    question,  \* the billing question out: "none", "open" (asked at the session's open) or "refusal"
    late,      \* answers still to come to questions given up on
    told,      \* what the last ended turn was told: "none", "ok", "failed" or "out"
    truth      \* history: `out` as the answer that settled the last refusal gave it

vars == <<out, turn, turns, waiting, waited, question, late, told, truth>>

Init ==
    /\ out \in BOOLEAN /\ turn = 0 /\ turns = 0 /\ waiting = FALSE /\ waited = 0
    /\ question = "open" /\ late = 0 /\ told = "none" /\ truth = FALSE

Provider == out' = ~out /\ UNCHANGED <<turn, turns, waiting, waited, question, late, told, truth>>

Open ==
    /\ turn = 0 /\ turns < MaxTurns /\ turns' = turns + 1 /\ turn' = turns + 1
    /\ UNCHANGED <<out, waiting, waited, question, late, told, truth>>

Works ==
    /\ turn # 0 /\ ~waiting /\ turn' = 0 /\ told' = "ok"
    /\ UNCHANGED <<out, turns, waiting, waited, question, late, truth>>

Refused ==
    /\ turn # 0 /\ ~waiting /\ waiting' = TRUE /\ waited' = 0
    /\ question' = (IF question = "none" THEN "refusal" ELSE question)
    /\ UNCHANGED <<out, turn, turns, late, told, truth>>

Settle(says) == /\ waiting' = FALSE /\ waited' = 0 /\ turn' = 0 /\ told' = (IF says THEN "out" ELSE "failed")

Answered ==
    /\ question # "none" /\ question' = "none"
    /\ UNCHANGED <<out, turns, late>>
    /\ IF waiting THEN Settle(out) /\ truth' = out ELSE UNCHANGED <<turn, waiting, waited, told, truth>>

\* The answer to a question given up on.
LateAnswer ==
    /\ late > 0 /\ late' = late - 1
    /\ IF Fault = "late" /\ waiting THEN Settle(out) /\ truth' = out
       ELSE UNCHANGED <<turn, waiting, waited, told, truth>>
    /\ UNCHANGED <<out, turns, question>>

Tick ==
    /\ waiting
    /\ IF waited + 1 < Wait \/ Fault = "forever"
       THEN waited' = (IF waited <= Wait THEN waited + 1 ELSE waited) /\ UNCHANGED <<turn, waiting, question, late, told, truth>>
       ELSE Settle(FALSE) /\ truth' = FALSE /\ question' = "none" /\ late' = late + 1
    /\ UNCHANGED <<out, turns>>

Next == Provider \/ Open \/ Works \/ Refused \/ Answered \/ LateAnswer \/ Tick

Spec == Init /\ [][Next]_vars

TypeOK == turn \in 0..MaxTurns /\ waited \in 0..(Wait + 1) /\ question \in {"none", "open", "refusal"} /\ late \in 0..MaxTurns
Bounded == waiting => waited < Wait
AskedWhileWaiting == waiting => question # "none"
OutOnlyWhenSaid == told = "out" => truth
\* The question of a refusal is out only while that refusal waits: nothing else, and no late answer, settles one.
QuestionForWaiting == question = "refusal" => waiting
=============================================================================
