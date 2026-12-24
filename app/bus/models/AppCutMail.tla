------------------------------ MODULE AppCutMail ------------------------------
(***************************************************************************)
(* Mail from another AI, and the server's end. A message is given to its   *)
(* AI in a turn: the one it opens, or one that is open (a steer). While    *)
(* that turn is open the driver's record names the bus attempts it holds   *)
(* (SessionSnapshot::turn_gives). A server that ends then has cut the      *)
(* turn: the next one queues those messages again                          *)
(* (BusEngine::give_cut_turn_again, asked by the engine at its open) and   *)
(* gives each once more, saying so, as v1.0.80 (src/sync/hub.cpp           *)
(* 2175-2216). A message whose turn ended is never given again. To an AI   *)
(* the person stopped it waits for the person's prompt.                    *)
(*                                                                         *)
(* The bus's commit and the driver's (cut_gives_requeued) are two: a       *)
(* server may end between them (Restart with half), and the next asks the  *)
(* bus again, which must change nothing.                                   *)
(*                                                                         *)
(* A step is taken with the ticks that follow it: what can be given is     *)
(* given (Settle).                                                         *)
(*                                                                         *)
(* Fault names a reversed witness: "dropped" (v2 before: a cut turn's mail *)
(* stays as it was delivered), "forgetssteers" (only what opened the turn *)
(* comes back), "unmarked" (given again without saying so), "endedtoo"     *)
(* (mail of a turn that ended comes back too), "wakesstopped" (given to an *)
(* AI the person stopped).                                                 *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Msgs, MaxRestarts, Fault

ASSUME Fault \in {"none", "dropped", "forgetssteers", "unmarked", "endedtoo", "wakesstopped"}

VARIABLES
    stage,      \* [m -> "none" (not sent), "queued" (it waits), "given" (in the open turn), "done" (its turn ended)]
    steered,    \* [m -> BOOLEAN]: given into a turn that was open already
    again,      \* [m -> BOOLEAN]: BusMessage::given_again
    writes,     \* [m -> Nat]: how often the driver was written it
    marked,     \* [m -> BOOLEAN]: the last of them said that it is given again
    open,       \* the AI's turn is open
    stopped,    \* stopped by the person
    restarts,
    woken,      \* history: a stopped AI was given something
    cuts        \* [m -> Nat], history: how often a server's end cut a turn that held it

vars == <<stage, steered, again, writes, marked, open, stopped, restarts, woken, cuts>>

Stages == {"none", "queued", "given", "done"}

TypeOK ==
    /\ stage \in [Msgs -> Stages] /\ steered \in [Msgs -> BOOLEAN] /\ again \in [Msgs -> BOOLEAN]
    /\ writes \in [Msgs -> Nat] /\ marked \in [Msgs -> BOOLEAN] /\ cuts \in [Msgs -> Nat]
    /\ open \in BOOLEAN /\ stopped \in BOOLEAN /\ restarts \in Nat /\ woken \in BOOLEAN

Init ==
    /\ stage = [m \in Msgs |-> "none"] /\ steered = [m \in Msgs |-> FALSE] /\ again = [m \in Msgs |-> FALSE]
    /\ writes = [m \in Msgs |-> 0] /\ marked = [m \in Msgs |-> FALSE] /\ cuts = [m \in Msgs |-> 0]
    /\ open = FALSE /\ stopped = FALSE /\ restarts = 0 /\ woken = FALSE

\* The ticks after a step that left the stages st, the again marks ag, the turn open or not (op) and the AI stopped or
\* not (sp): what waits is given together, into the open turn or into one it opens.
Settle(st, ag, op, sp) ==
    LET goes == IF sp /\ Fault # "wakesstopped" THEN {} ELSE {m \in Msgs : st[m] = "queued"}
    IN /\ stage' = [m \in Msgs |-> IF m \in goes THEN "given" ELSE st[m]]
       /\ steered' = [m \in Msgs |-> IF m \in goes THEN op ELSE steered[m]]
       /\ writes' = [m \in Msgs |-> IF m \in goes THEN writes[m] + 1 ELSE writes[m]]
       /\ marked' = [m \in Msgs |-> IF m \in goes THEN ag[m] /\ Fault # "unmarked" ELSE marked[m]]
       /\ again' = ag
       /\ open' = (op \/ goes # {})
       /\ woken' = (woken \/ (sp /\ goes # {}))

Send(m) ==
    /\ stage[m] = "none"
    /\ Settle([stage EXCEPT ![m] = "queued"], again, open, stopped)
    /\ UNCHANGED <<stopped, restarts, cuts>>

EndTurn ==
    /\ open
    /\ Settle([m \in Msgs |-> IF stage[m] = "given" THEN "done" ELSE stage[m]], again, FALSE, stopped)
    /\ UNCHANGED <<stopped, restarts, cuts>>

\* The person's /stop: the turn runs on until its driver ends it.
Stop ==
    /\ stopped' = TRUE
    /\ UNCHANGED <<stage, steered, again, writes, marked, open, restarts, woken, cuts>>

\* The person's prompt opens a turn; what waited for it follows into that turn.
Person ==
    /\ ~open
    /\ stopped' = FALSE
    /\ Settle(stage, again, TRUE, FALSE)
    /\ UNCHANGED <<restarts, cuts>>

Back(m) ==
    \/ stage[m] = "given" /\ Fault # "dropped" /\ ~(steered[m] /\ Fault = "forgetssteers")
    \/ stage[m] = "done" /\ Fault = "endedtoo"

\* The server ends and the next one runs. Whether one ended half way in between changes nothing that is seen.
Restart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ cuts' = [m \in Msgs |-> IF stage[m] = "given" THEN cuts[m] + 1 ELSE cuts[m]]
    /\ Settle([m \in Msgs |-> IF Back(m) THEN "queued" ELSE IF stage[m] = "given" THEN "done" ELSE stage[m]],
              [m \in Msgs |-> again[m] \/ Back(m)], FALSE, stopped)
    /\ UNCHANGED stopped

Next == (\E m \in Msgs : Send(m)) \/ EndTurn \/ Stop \/ Person \/ Restart

Spec == Init /\ [][Next]_vars

\* Written once, and once more for every turn that was cut under it: never lost, and never twice for one reason. One that
\* waits is owed one write more.
OncePerCut ==
    \A m \in Msgs :
        /\ stage[m] = "none" => writes[m] = 0
        /\ stage[m] = "queued" => writes[m] = cuts[m]
        /\ stage[m] \in {"given", "done"} => writes[m] = cuts[m] + 1
\* Whoever is given a message again is told so.
AgainSaysSo == \A m \in Msgs : writes[m] > 1 => marked[m]
\* It waits only for the person.
WaitsOnlyStopped == \A m \in Msgs : stage[m] = "queued" => stopped
StoppedIsNotWoken == ~woken
=============================================================================
