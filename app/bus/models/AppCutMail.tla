------------------------------ MODULE AppCutMail ------------------------------
(***************************************************************************)
(* Mail from another AI, and the server's end. A message is given to its   *)
(* AI in a turn: the one it opens, or one that is open (a steer). While    *)
(* that turn is open the driver's record names the bus attempts it holds   *)
(* (SessionSnapshot::turn_gives). A server that ends then has cut the      *)
(* turn: the next one queues those messages again                          *)
(* (BusEngine::give_cut_turn_again, asked by the engine at its open) and   *)
(* marks the resend when the driver might have read the message. A steer *)
(* held unwritten can instead go back to the bus as an ordinary delivery. *)
(* A message whose turn ended is never sent again. It waits for a prompt  *)
(* when the person has stopped the AI.                                   *)
(*                                                                         *)
(* The bus's commit and the driver's (cut_gives_requeued) are two: a       *)
(* server may end between them (Restart with half), and the next asks the  *)
(* bus again, which must change nothing.                                   *)
(*                                                                         *)
(* Holds: a harness that takes no steer while it answers (Antigravity). A  *)
(* message for its open turn is held by the session, unwritten, though the *)
(* bus has it as delivered; when the harness has answered it is written,   *)
(* and the turn goes on. A /stop moves it to the session's own queue       *)
(* ("kept"), and from then it is there alone. The orderly shutdown path  *)
(* also preserves an unwritten steer through a single durable session     *)
(* queue. The restart action below models a cold crash and bus recovery.   *)
(*                                                                         *)
(* A step is taken with the ticks that follow it: what can be given is     *)
(* given (Settle).                                                         *)
(*                                                                         *)
(* Fault names a reversed witness: "dropped" (v2 before: a cut turn's mail *)
(* stays as it was delivered), "forgetssteers" (only what opened the turn *)
(* comes back), "unmarked" (given again without saying so), "endedtoo"     *)
(* (mail of a turn that ended comes back too), "wakesstopped" (given to an *)
(* AI the person stopped), "twoplaces" (what a /stop keeps is still named  *)
(* as the open turn's, so a restart gives it from both), "marksunwritten" *)
(* (an unwritten first delivery is falsely marked as a resend).           *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Msgs, MaxRestarts, Holds, Fault

ASSUME Fault \in {"none", "dropped", "forgetssteers", "unmarked", "endedtoo", "wakesstopped", "twoplaces", "marksunwritten"}
ASSUME Holds \in BOOLEAN

VARIABLES
    stage,      \* [m -> "none" (not sent), "queued" (it waits), "given" (in the open turn), "done" (its turn ended),
                \* "held" (for the open turn, unwritten), "kept" (in the session's own durable queue)]
    steered,    \* [m -> BOOLEAN]: given into a turn that was open already
    again,      \* [m -> BOOLEAN]: a queued delivery may have been read in an earlier cut turn
    writes,     \* [m -> Nat]: how often the driver was written it
    marked,     \* [m -> BOOLEAN]: the last of them said that it is given again
    open,       \* the AI's turn is open
    nonPeer,    \* the open turn began with a person's prompt or a recovery wake
    stopped,    \* stopped by the person
    restarts,
    twice,      \* the messages that wait in the session's queue and in the bus at once (only the fault makes one)
    woken,      \* history: a stopped AI was given something
    cuts        \* [m -> Nat], history: how often a server's end cut a turn that held it

vars == <<stage, steered, again, writes, marked, open, nonPeer, stopped, restarts, twice, woken, cuts>>

Stages == {"none", "queued", "given", "done", "held", "kept"}
In(st, s) == {m \in Msgs : st[m] = s}
WriteCount(m) == IF m \in twice THEN 2 ELSE 1

TypeOK ==
    /\ stage \in [Msgs -> Stages] /\ steered \in [Msgs -> BOOLEAN] /\ again \in [Msgs -> BOOLEAN]
    /\ writes \in [Msgs -> Nat] /\ marked \in [Msgs -> BOOLEAN] /\ cuts \in [Msgs -> Nat]
    /\ open \in BOOLEAN /\ nonPeer \in BOOLEAN /\ stopped \in BOOLEAN
    /\ nonPeer => open
    /\ restarts \in Nat /\ woken \in BOOLEAN /\ twice \subseteq Msgs

Init ==
    /\ stage = [m \in Msgs |-> "none"] /\ steered = [m \in Msgs |-> FALSE] /\ again = [m \in Msgs |-> FALSE]
    /\ writes = [m \in Msgs |-> 0] /\ marked = [m \in Msgs |-> FALSE] /\ cuts = [m \in Msgs |-> 0]
    /\ open = FALSE /\ nonPeer = FALSE /\ stopped = FALSE /\ restarts = 0 /\ woken = FALSE /\ twice = {}

\* The ticks after a step that left the stages st, the again marks ag, the turn open or not (op) and the AI stopped or
\* not (sp): what waits is given together, into the open turn or into one it opens. A recovering Mock session accepts
\* the bus batch into its local queue before it starts the recovery wake. Antigravity holds it for the open turn.
Settle(st, ag, op, sp, park) ==
    LET goes == IF sp /\ Fault # "wakesstopped" THEN {} ELSE {m \in Msgs : st[m] = "queued"}
        writ == IF op /\ (Holds \/ park) THEN {} ELSE goes
    IN /\ stage' = [m \in Msgs |-> IF m \in writ THEN "given"
                                    ELSE IF m \in goes THEN IF park THEN "kept" ELSE "held"
                                    ELSE st[m]]
       /\ steered' = [m \in Msgs |-> IF m \in goes THEN op /\ ~park ELSE steered[m]]
       /\ writes' = [m \in Msgs |-> IF m \in writ THEN writes[m] + WriteCount(m) ELSE writes[m]]
       /\ marked' = [m \in Msgs |-> IF m \in writ THEN ag[m] /\ Fault # "unmarked" ELSE marked[m]]
       /\ again' = [m \in Msgs |-> ag[m] /\ m \notin writ]
       /\ open' = (op \/ goes # {})
       /\ woken' = (woken \/ (sp /\ goes # {}))

\* One bundle at a time is held or kept, so that the queue's order needs no model.
Send(m) ==
    /\ stage[m] = "none"
    /\ open /\ ~stopped /\ Holds => In(stage, "held") = {} /\ In(stage, "kept") = {}
    /\ Settle([stage EXCEPT ![m] = "queued"], again, open, stopped, FALSE)
    /\ UNCHANGED <<nonPeer, stopped, restarts, twice, cuts>>

\* The harness has answered. What is held for the turn is written and the turn goes on; else the turn ends, and what a
\* /stop kept opens the next, unless the AI is stopped still.
GoesOn == In(stage, "held") # {}
EndTurn ==
    /\ open
    /\ IF GoesOn
       THEN /\ stage' = [m \in Msgs |-> IF stage[m] = "held" THEN "given" ELSE stage[m]]
            /\ writes' = [m \in Msgs |-> IF stage[m] = "held" THEN writes[m] + WriteCount(m) ELSE writes[m]]
            /\ marked' = [m \in Msgs |-> IF stage[m] = "held" THEN again[m] /\ Fault # "unmarked" ELSE marked[m]]
            /\ again' = [m \in Msgs |-> again[m] /\ stage[m] # "held"]
            /\ UNCHANGED <<steered, open, nonPeer, woken>>
       ELSE /\ nonPeer' = FALSE
            /\ Settle([m \in Msgs |-> IF stage[m] = "given" THEN "done"
                                      ELSE IF stage[m] = "kept" /\ ~stopped THEN "queued" ELSE stage[m]],
                       again, FALSE, stopped, FALSE)
    /\ UNCHANGED <<stopped, restarts, twice, cuts>>

\* The person's /stop: the turn runs on until its driver ends it.
Stop ==
    /\ stopped' = TRUE
    /\ stage' = [m \in Msgs |-> IF stage[m] = "held" THEN "kept" ELSE stage[m]]
    /\ UNCHANGED <<steered, again, writes, marked, open, nonPeer, restarts, twice, woken, cuts>>

\* The person's prompt opens a turn; what waited for it follows into that turn.
Person ==
    /\ ~open
    /\ Holds => In(stage, "kept") = {} \/ In(stage, "queued") = {}
    /\ stopped' = FALSE
    /\ nonPeer' = TRUE
    /\ Settle(stage, again, TRUE, FALSE, FALSE)
    /\ UNCHANGED <<restarts, twice, cuts>>

\* What a /stop kept is still named as the open turn's: the bus gives it, and the session's queue gives it too.
TwoPlaces == Fault = "twoplaces" /\ open

Back(m) ==
    \/ stage[m] \in {"given", "held"} /\ Fault # "dropped" /\ ~(steered[m] /\ Fault = "forgetssteers")
    \/ stage[m] = "done" /\ Fault = "endedtoo"
    \/ stage[m] = "kept" /\ TwoPlaces

\* The server ends and the next one runs. Whether one ended half way in between changes nothing that is seen.
Restart ==
    /\ restarts < MaxRestarts
    \* The walk excludes a second interruption while a running session already owns a queued batch. This step
    \* isolates the bus replay; the previously stopped case still checks that kept mail has one owner.
    /\ In(stage, "kept") = {} \/ stopped
    /\ twice' = twice \cup (IF TwoPlaces THEN In(stage, "kept") ELSE {})
    /\ restarts' = restarts + 1
    /\ cuts' = [m \in Msgs |-> IF stage[m] = "given" THEN cuts[m] + 1 ELSE cuts[m]]
    \* Recovery starts cut person or wake turns separately, before handing over waiting mail.
    /\ nonPeer' = (nonPeer /\ ~stopped)
    /\ Settle([m \in Msgs |-> IF Back(m) THEN "queued" ELSE IF stage[m] \in {"given", "held"} THEN "done" ELSE stage[m]],
              [m \in Msgs |-> again[m] \/
                  (Back(m) /\ (stage[m] = "given" \/ Fault = "marksunwritten"))], nonPeer', stopped, nonPeer' /\ ~Holds)
    /\ UNCHANGED stopped

Next == (\E m \in Msgs : Send(m)) \/ EndTurn \/ Stop \/ Person \/ Restart

Spec == Init /\ [][Next]_vars

\* A message never belongs to both the bus and the durable session queue.
OneOwner == twice = {}

\* Written once, and once more for every turn that was cut under it: never lost, and never twice for one reason. One that
\* waits is owed one write more.
OncePerCut ==
    \A m \in Msgs :
        /\ stage[m] = "none" => writes[m] = 0
        /\ stage[m] \in {"queued", "held", "kept"} => writes[m] = cuts[m]
        /\ stage[m] \in {"given", "done"} => writes[m] = cuts[m] + 1
\* Whoever is given a message again is told so.
AgainSaysSo == \A m \in Msgs : writes[m] > 1 => marked[m]
\* The model knows whether its fake driver was written the message. A first delivery carries no resend notice.
NeverMarksFirst == \A m \in Msgs : writes[m] <= 1 => ~marked[m]
\* It waits only for the person.
WaitsOnlyStopped == \A m \in Msgs : stage[m] = "queued" => stopped
StoppedIsNotWoken == ~woken
=============================================================================
