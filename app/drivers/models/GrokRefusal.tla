----------------------------- MODULE GrokRefusal -----------------------------
(***************************************************************************)
(* A prompt Grok refuses with no reason, or for usage with no reset time   *)
(* (app/drivers/grok_billing.cpp). The refusal waits for one answer about  *)
(* the billing, which says whether the account is out and until when, and  *)
(* is told then; or as it was, when no answer comes in time or the process *)
(* ends first. A refusal for usage is told as out either way.              *)
(*                                                                         *)
(* The turn never stays open for good. A refusal with no reason is told as *)
(* out only when the billing said the credits are used up, since the last  *)
(* turn that was answered: while it did, nothing is asked again. A late    *)
(* answer settles nothing, and a stop meanwhile ends the turn as stopped.  *)
(*                                                                         *)
(* Kept out: the period's end passing (grok_used_up_ is dropped then, the  *)
(* same as after an answered turn), and an own turn of Grok's that begins  *)
(* while a refusal waits (GrokOwnTurn.tla), and a message given to the turn*)
(* while it waits, which is not written into it (acp_refusals_test.cpp).   *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxTurns, Wait, Fault

VARIABLES
    out,       \* the provider: the included credits are used up
    up,        \* Grok's process runs
    turn,      \* the open turn, 0 when none
    turns,     \* turns opened
    waiting,   \* the open turn's prompt was refused, and the refusal waits
    limit,     \* and it was refused for usage
    waited,    \* ticks since
    question,  \* the billing question out: "none", "refusal", or "open": no refusal waits for it
    late,      \* answers still to come to questions given up on
    known,     \* the last answer said used up, and no turn was answered since
    told,      \* what the last ended turn was told: "none", "ok", "failed", "out" or "stopped"
    truth      \* history: told "out" on a billing answer that said so, or on Grok's own word

vars == <<out, up, turn, turns, waiting, limit, waited, question, late, known, told, truth>>

Init ==
    /\ out \in BOOLEAN /\ up = TRUE /\ turn = 0 /\ turns = 0 /\ waiting = FALSE /\ limit = FALSE /\ waited = 0
    /\ question = "open" /\ late = 0 /\ known = FALSE /\ told = "none" /\ truth = FALSE

Provider ==
    /\ out' = ~out
    /\ UNCHANGED <<up, turn, turns, waiting, limit, waited, question, late, known, told, truth>>

\* A process that is gone is started again, and asks as it opens its session.
Open ==
    /\ turn = 0 /\ turns < MaxTurns /\ turns' = turns + 1 /\ turn' = turns + 1
    /\ up' = TRUE /\ question' = (IF up THEN question ELSE "open")
    /\ UNCHANGED <<out, waiting, limit, waited, late, known, told, truth>>

Close(as) == turn' = 0 /\ told' = as /\ waiting' = FALSE /\ limit' = FALSE /\ waited' = 0

Works ==
    /\ turn # 0 /\ ~waiting /\ Close("ok") /\ known' = FALSE
    /\ UNCHANGED <<out, up, turns, question, late, truth>>

Refused(usage) ==
    /\ turn # 0 /\ ~waiting
    /\ IF known
       THEN Close("out") /\ truth' = TRUE /\ UNCHANGED question
       ELSE /\ waiting' = TRUE /\ limit' = usage /\ waited' = 0
            /\ question' = (IF question = "none" THEN "refusal" ELSE question)
            /\ UNCHANGED <<turn, told, truth>>
    /\ UNCHANGED <<out, up, turns, late, known>>

Settle(says) == Close(IF says \/ limit THEN "out" ELSE "failed") /\ truth' = (says \/ limit)

Answered ==
    /\ up /\ question # "none" /\ question' = "none" /\ known' = out
    /\ UNCHANGED <<out, up, turns, late>>
    /\ IF waiting THEN Settle(out) ELSE UNCHANGED <<turn, waiting, limit, waited, told, truth>>

\* The answer to a question given up on.
LateAnswer ==
    /\ up /\ late > 0 /\ late' = late - 1
    /\ IF Fault = "late" /\ waiting THEN Settle(out)
       ELSE UNCHANGED <<turn, waiting, limit, waited, told, truth>>
    /\ UNCHANGED <<out, up, turns, question, known>>

Tick ==
    /\ waiting
    /\ IF waited + 1 < Wait \/ Fault = "forever"
       THEN /\ waited' = (IF waited <= Wait THEN waited + 1 ELSE waited)
            /\ UNCHANGED <<turn, waiting, limit, question, late, told, truth>>
       ELSE Settle(FALSE) /\ question' = "none" /\ late' = late + 1
    /\ UNCHANGED <<out, up, turns, known>>

\* Grok ends by itself while the refusal waits: it is told as it stood, never as a crash.
Exit ==
    /\ waiting /\ up' = FALSE /\ question' = "none" /\ late' = 0 /\ known' = FALSE
    /\ IF Fault = "crash" THEN Close("none") /\ UNCHANGED truth ELSE Settle(FALSE)
    /\ UNCHANGED <<out, turns>>

Stop ==
    /\ waiting /\ Close("stopped") /\ truth' = FALSE
    /\ question' = "open"  \* its answer still comes, and is a reading like the session's first
    /\ UNCHANGED <<out, up, turns, late, known>>

Next == \/ Provider \/ Open \/ Works \/ Refused(TRUE) \/ Refused(FALSE) \/ Answered \/ LateAnswer \/ Tick \/ Exit
        \/ Stop

Spec == Init /\ [][Next]_vars

TypeOK == turn \in 0..MaxTurns /\ waited \in 0..(Wait + 1) /\ question \in {"none", "open", "refusal"} /\ late \in 0..MaxTurns
Bounded == waiting => waited < Wait
AskedWhileWaiting == waiting => question # "none"
OutOnlyWhenSaid == told = "out" => truth
\* The question of a refusal is out only while that refusal waits: no late answer settles one.
QuestionForWaiting == question = "refusal" => waiting
RefusalTold == (turn = 0 /\ turns > 0) => told # "none"
=============================================================================
