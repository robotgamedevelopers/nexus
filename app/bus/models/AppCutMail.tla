------------------------------ MODULE AppCutMail ------------------------------
(***************************************************************************)
(* Mail from another AI, and the server's end. A message is given to its   *)
(* AI in a turn: the one it opens, or one that is open (a steer). While    *)
(* that turn is open the driver's record names the bus attempts it holds   *)
(* (SessionSnapshot::turn_gives). A server that ends then has cut the      *)
(* turn: the next one queues those messages again                          *)
(* (BusEngine::give_cut_turn_again, asked by the engine at its open) and   *)
(* marks the resend when the driver might have read the message. A steer *)
(* held unwritten moves with its attempt to the durable session queue.    *)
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
(* (an unwritten first delivery is falsely marked as a resend), "late"   *)
(* (replay behind a later arrival).                                       *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS Msgs, MaxRestarts, Holds, Fault

ASSUME Fault \in {"none", "dropped", "forgetssteers", "unmarked", "endedtoo", "wakesstopped", "twoplaces", "marksunwritten", "late"}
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
    claims,     \* attempt IDs still owned by the open turn, projected onto messages
    local,      \* messages in the durable driver queue
    heldQ,      \* unwritten steers in the open turn
    priority,   \* cut deliveries still ahead of later work, whether marked or unwritten
    waiting,    \* bus dispatch order
    sent,       \* original send order, independent of each restart
    batch,      \* writes in this step, including every body within each prompt
    woken,      \* history: a stopped AI was given something
    cuts        \* [m -> Nat], history: how often a server's end cut a turn that held it

vars == <<stage, steered, again, writes, marked, open, nonPeer, stopped, restarts, claims, local, heldQ, priority, waiting, sent, batch, woken, cuts>>

Stages == {"none", "queued", "given", "done", "held", "kept"}
In(st, s) == {m \in Msgs : st[m] = s}
Items(q) == {q[i] : i \in DOMAIN q}
InOrder(ms) == SelectSeq(sent, LAMBDA m : m \in ms)

TypeOK ==
    /\ stage \in [Msgs -> Stages] /\ steered \in [Msgs -> BOOLEAN] /\ again \in [Msgs -> BOOLEAN]
    /\ writes \in [Msgs -> Nat] /\ marked \in [Msgs -> BOOLEAN] /\ cuts \in [Msgs -> Nat]
    /\ open \in BOOLEAN /\ nonPeer \in BOOLEAN /\ stopped \in BOOLEAN
    /\ nonPeer => open
    /\ restarts \in Nat /\ woken \in BOOLEAN /\ claims \subseteq Msgs /\ Items(local) \subseteq Msgs /\ Items(heldQ) \subseteq Msgs /\ priority \subseteq Msgs
    /\ Items(sent) \subseteq Msgs /\ Items(waiting) \subseteq Msgs /\ Items(batch) \subseteq Msgs

Init ==
    /\ stage = [m \in Msgs |-> "none"] /\ steered = [m \in Msgs |-> FALSE] /\ again = [m \in Msgs |-> FALSE]
    /\ writes = [m \in Msgs |-> 0] /\ marked = [m \in Msgs |-> FALSE] /\ cuts = [m \in Msgs |-> 0]
    /\ open = FALSE /\ nonPeer = FALSE /\ stopped = FALSE /\ restarts = 0 /\ woken = FALSE /\ claims = {} /\ local = <<>> /\ heldQ = <<>> /\ priority = {}
    /\ waiting = <<>> /\ sent = <<>> /\ batch = <<>>

PutBack(replay, later) == IF Fault = "late" THEN later \o replay ELSE replay \o later

\* Two cross-queue observations from the walk. 0 is Nexus's own recovery
\* prompt. 1 is the cut delivery. 2 is a queued person prompt after the
\* peer opener, or a checkpointed held steer after a person's turn.
RecoveryQueue(wake, replay, later) ==
    (IF wake THEN <<0>> ELSE <<>>) \o PutBack(replay, later)

\* One dispatch cycle. Replays join the session ahead of later work, behind
\* any active wake. Ordinary bus mail cannot steer past a queued replay.
Settle(st, ag, op, sp, queue, turn, kept, recover) ==
    LET blocked == sp /\ Fault # "wakesstopped"
        replay == IF blocked THEN <<>> ELSE SelectSeq(queue, LAMBDA m : m \in recover)
        pending == PutBack(replay, kept)
        fresh == SelectSeq(queue, LAMBDA m : m \notin recover)
        \* The walk has one replay batch and at most one saved steer
        \* bundle. They are distinct queue entries even on the same cut.
        \* Only the head opens. The saved bundle has never been written.
        first == IF blocked \/ op \/ pending = <<>> THEN <<>>
                 ELSE SelectSeq(pending, LAMBDA m : (writes[m] > 0) = (writes[Head(pending)] > 0))
        later == SubSeq(pending, Len(first) + 1, Len(pending))
        busy == Items(later) \cap recover # {}
        takes == IF blocked \/ busy THEN <<>> ELSE fresh
        hold == Holds /\ (op \/ first # <<>>)
        writ == IF hold THEN first ELSE first \o takes
        goes == Items(first) \cup Items(takes)
    IN /\ waiting' = IF blocked THEN queue ELSE IF busy THEN fresh ELSE <<>>
       /\ local' = later
       /\ claims' = turn \cup goes
       /\ heldQ' = IF hold THEN takes ELSE <<>>
       /\ priority' = recover \ Items(writ)
       /\ batch' = writ
       /\ stage' = [m \in Msgs |-> IF m \in Items(writ) THEN "given"
                                    ELSE IF m \in Items(heldQ') THEN "held"
                                    ELSE IF m \in Items(local') THEN "kept"
                                    ELSE st[m]]
       /\ steered' = [m \in Msgs |-> IF m \in goes THEN m \in Items(takes) /\ (op \/ first # <<>>) ELSE steered[m]]
       /\ writes' = [m \in Msgs |-> IF m \in Items(writ) THEN writes[m] + 1 ELSE writes[m]]
       /\ marked' = [m \in Msgs |-> IF m \in Items(writ) THEN ag[m] /\ Fault # "unmarked" ELSE marked[m]]
       /\ again' = [m \in Msgs |-> ag[m] /\ m \notin Items(writ)]
       /\ open' = (op \/ goes # {})
       /\ woken' = (woken \/ (sp /\ goes # {}))

\* The Antigravity walk allows one outstanding held bundle.
Send(m) ==
    /\ stage[m] = "none"
    /\ open /\ ~stopped /\ Holds => In(stage, "held") = {} /\ In(stage, "kept") = {}
    /\ sent' = Append(sent, m)
    /\ Settle([stage EXCEPT ![m] = "queued"], again, open, stopped, Append(waiting, m), claims, local, priority)
    /\ UNCHANGED <<nonPeer, stopped, restarts, cuts>>

\* The harness has answered. What is held for the turn is written and the turn goes on; else the turn ends, and what a
\* /stop kept opens the next, unless the AI is stopped still.
GoesOn == In(stage, "held") # {}
EndTurn ==
    /\ open
    /\ IF GoesOn
       THEN /\ stage' = [m \in Msgs |-> IF stage[m] = "held" THEN "given" ELSE stage[m]]
            /\ writes' = [m \in Msgs |-> IF stage[m] = "held" THEN writes[m] + 1 ELSE writes[m]]
            /\ marked' = [m \in Msgs |-> IF stage[m] = "held" THEN again[m] /\ Fault # "unmarked" ELSE marked[m]]
            /\ again' = [m \in Msgs |-> again[m] /\ stage[m] # "held"]
            /\ batch' = heldQ
            /\ heldQ' = <<>>
            /\ UNCHANGED <<steered, open, nonPeer, woken, waiting, claims, local, priority>>
       ELSE /\ nonPeer' = FALSE
            /\ Settle([m \in Msgs |-> IF stage[m] = "given" THEN "done" ELSE stage[m]],
                       again, FALSE, stopped, waiting, {}, local, priority)
    /\ UNCHANGED <<stopped, restarts, sent, cuts>>

\* The person's /stop: the turn runs on until its driver ends it.
Stop ==
    /\ stopped' = TRUE
    /\ local' = local \o heldQ
    /\ heldQ' = <<>>
    /\ claims' = IF Fault = "twoplaces" THEN claims ELSE claims \ In(stage, "held")
    /\ batch' = <<>>
    /\ stage' = [m \in Msgs |-> IF stage[m] = "held" THEN "kept" ELSE stage[m]]
    /\ UNCHANGED <<steered, again, writes, marked, open, nonPeer, restarts, priority, waiting, sent, woken, cuts>>

\* The person's prompt opens a turn; what waited for it follows into that turn.
Person ==
    /\ ~open
    /\ Holds => In(stage, "kept") = {} \/ In(stage, "queued") = {}
    /\ stopped' = FALSE
    /\ nonPeer' = TRUE
    /\ Settle(stage, again, TRUE, FALSE, waiting, claims, local, priority)
    /\ UNCHANGED <<restarts, sent, cuts>>

\* Recovery reads the durable turn claims, not the classification being checked.
Back(m) ==
    \/ m \in claims \ Items(heldQ) /\ Fault # "dropped" /\ ~(steered[m] /\ Fault = "forgetssteers")
    \/ stage[m] = "done" /\ Fault = "endedtoo"

\* The server ends and the next one runs. Whether one ended half way in between changes nothing that is seen.
Restart ==
    /\ restarts < MaxRestarts
    \* The walk excludes a second interruption while a running session already owns a queued batch. This step
    \* isolates the bus replay; the previously stopped case still checks that kept mail has one owner.
    /\ In(stage, "kept") = {} \/ stopped
    /\ restarts' = restarts + 1
    /\ cuts' = [m \in Msgs |-> IF stage[m] = "given" THEN cuts[m] + 1 ELSE cuts[m]]
    \* Recovery starts cut person or wake turns separately, before handing over waiting mail.
    /\ nonPeer' = (nonPeer /\ ~stopped)
    /\ Settle([m \in Msgs |-> IF Back(m) THEN "queued" ELSE IF stage[m] \in {"given", "held"} THEN "done" ELSE stage[m]],
              [m \in Msgs |-> again[m] \/ (Back(m) /\ stage[m] = "given") \/
                  (m \in Items(heldQ) /\ Fault = "marksunwritten")], nonPeer', stopped,
              PutBack(InOrder({m \in Msgs : Back(m)}), waiting), {}, heldQ \o local,
              priority \cup Items(heldQ) \cup {m \in Msgs : Back(m)})
    /\ UNCHANGED <<stopped, sent>>

Next == (\E m \in Msgs : Send(m)) \/ EndTurn \/ Stop \/ Person \/ Restart

Spec == Init /\ [][Next]_vars

\* A message never belongs to both the bus and the durable session queue.
OneOwner ==
    /\ Items(sent) = {m \in Msgs : stage[m] # "none"}
    /\ claims \cap Items(local) = {}
    /\ (claims \cup Items(local)) \cap Items(waiting) = {}
    /\ claims = In(stage, "given") \cup In(stage, "held")
    /\ Items(local) = In(stage, "kept")
    /\ Items(heldQ) = In(stage, "held")
    /\ Items(waiting) = In(stage, "queued")

\* Compare actual dispatch and driver batches to send history, including duplicate entries.
ReplayFirst ==
    /\ waiting = InOrder(Items(waiting))
    /\ batch = InOrder(Items(batch))
    /\ local = InOrder(Items(local))
    /\ heldQ = InOrder(Items(heldQ))
    /\ \A i \in DOMAIN sent : sent[i] \in priority =>
          \A j \in DOMAIN sent : j > i => sent[j] \notin Items(batch)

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
\* A bus row waits for the person or for a priority replay in front of it.
WaitsOnlyStopped == \A m \in Msgs : stage[m] = "queued" => stopped \/ (open /\ Items(local) \cap priority # {})
StoppedIsNotWoken == ~woken
=============================================================================
