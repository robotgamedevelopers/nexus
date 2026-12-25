---------------------------- MODULE AppModelLimit ----------------------------
(* A session at a limit that another model or account may lift               *)
(* (app/drivers/model_limit.h): no turn opens until another is chosen, by the *)
(* person or by the server, or the limit is otherwise over, and what came      *)
(* meanwhile waits in the queue, in order. The work the limit cut goes on      *)
(* first: by a word to go on ("go"), whose turn works on the request before    *)
(* it, or, on another harness, which has none of the conversation, by that     *)
(* request itself. "person" and "peer" are whose a prompt is: a stop keeps the *)
(* other AIs' alone. "account" is an account's limit, on the automatic choice: *)
(* the server moves the session, or finds nothing (Left): then the session is  *)
(* down, with what waits, until a prompt or another account.                   *)
(* Left out: a hold for a missing login, an account's reset, which accounts    *)
(* are tried (app_engine_account_settle), and the harness's own wakes, whose   *)
(* turns open through the same one gate (sessions.cpp open_turn_internal) and  *)
(* are app_drivers_model_limit's to test. The walk moves only within one       *)
(* harness: the other's request is app_drivers_model_limit's too.              *)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue,
          Fault    \* "none"; "drain": the limit's turn end opens the next; "stophides": a stop only hides the choice;
                   \* "stuck": the choice does not open what waited; "lost": the cut work is not gone on with;
                   \* "leftdrain": with no other account what waits goes on, to be refused in its turn;
                   \* "goasks": a turn that only goes on is taken for a request of its own

VARIABLES
    open,       \* a turn is open
    doomed,     \* and the person has stopped it
    waiting,    \* what is waited for: "no", another "model", another "account"
    owed,       \* ghost: a limit cut work that has not gone on, been answered, stopped or left
    stopped,    \* the person stopped the AI
    down,       \* no other account was found: nothing goes by itself
    req,        \* whose request the open turn, or the last one if it was never answered, works on: "no", "person", "peer"
    q,          \* what waits
    limited     \* a turn has ended at the limit since the person last chose or stopped, or the AI answered

vars == <<open, doomed, waiting, stopped, down, req, q, limited, owed>>
Held(w) == w # "no"

Init == /\ open = FALSE /\ doomed = FALSE /\ waiting = "no" /\ stopped = FALSE /\ down = FALSE /\ req = "no" /\ q = <<>>
        /\ limited = FALSE /\ owed = FALSE

\* The request of a turn that `head` opens, where the one before it worked on `was`.
Works(head, was) == IF head # "go" THEN head ELSE IF Fault = "goasks" THEN "no" ELSE was

\* No turn is open: the next one opens, unless something holds it.
Drain(queue, held, was) ==
    IF held \/ queue = <<>> THEN open' = FALSE /\ q' = queue /\ req' = was
    ELSE open' = TRUE /\ q' = Tail(queue) /\ req' = Works(Head(queue), was)

Send(who) ==
    /\ Len(q) < MaxQueue
    /\ UNCHANGED <<waiting, limited, owed>>
    /\ IF stopped /\ who = "peer"
       THEN q' = Append(q, who) /\ UNCHANGED <<open, doomed, stopped, down, req>>
       ELSE IF stopped      \* the person's prompt ends the stop and goes first
       THEN /\ stopped' = FALSE /\ UNCHANGED doomed
            /\ IF open \/ Held(waiting) THEN q' = <<who>> \o q /\ UNCHANGED <<open, down, req>>
               ELSE open' = TRUE /\ down' = FALSE /\ req' = who /\ UNCHANGED q
       ELSE /\ UNCHANGED <<stopped, doomed>>
            /\ IF open \/ Held(waiting) THEN q' = Append(q, who) /\ UNCHANGED <<open, down, req>>
               ELSE down' = FALSE /\ Drain(Append(q, who), FALSE, req)     \* it tries again, for what waited first

Answer ==
    /\ open /\ doomed' = FALSE /\ waiting' = "no" /\ limited' = FALSE /\ owed' = FALSE
    /\ Drain(q, stopped, "no") /\ UNCHANGED <<stopped, down>>

Limit(kind) ==
    /\ open /\ doomed' = FALSE /\ waiting' = (IF doomed THEN waiting ELSE kind) /\ limited' = (limited \/ ~doomed)
    /\ owed' = (owed \/ ~doomed)
    /\ Drain(q, stopped \/ (Held(waiting') /\ Fault # "drain"), req) /\ UNCHANGED <<stopped, down>>

\* Another model, or another account, whoever chose it: the cut work goes on, then what waited. `fresh`: on another harness.
Choose(kind, fresh) ==
    /\ limited' = (limited /\ waiting # "no" /\ kind = "model" /\ waiting = "account") /\ UNCHANGED <<stopped, doomed>>
    /\ down' = (down /\ kind = "model")
    /\ LET ends == Held(waiting) /\ (kind = "account" \/ waiting = "model")
           cut == IF Fault = "lost" THEN <<>> ELSE IF fresh THEN <<req>> ELSE <<"go">> IN
       /\ waiting' = IF ends THEN "no" ELSE waiting
       /\ owed' = (owed /\ (~ends \/ Fault = "lost"))
       /\ IF ends /\ ~open /\ Fault # "stuck" THEN Drain(cut \o q, stopped, req)
          ELSE IF down /\ ~down' THEN Drain(q, stopped, req)
          ELSE UNCHANGED <<open, q, req>>

\* The server found no other account: the session's own is out, and what waits is kept.
Left ==
    /\ waiting = "account" /\ waiting' = "no" /\ owed' = FALSE /\ limited' = FALSE /\ down' = TRUE
    /\ UNCHANGED <<stopped, doomed>>
    /\ Drain(q, stopped \/ Fault # "leftdrain", req)

Stop ==
    /\ stopped' = TRUE /\ doomed' = open /\ limited' = FALSE /\ owed' = FALSE /\ req' = "no" /\ UNCHANGED <<open, down>>
    /\ waiting' = IF Fault = "stophides" THEN waiting ELSE "no"
    /\ q' = SelectSeq(q, LAMBDA who : who = "peer")

\* The person prompted another of the AI's sessions: this one's stop is over too.
EndStop ==
    /\ stopped /\ stopped' = FALSE /\ UNCHANGED <<doomed, waiting, limited, owed, down>>
    /\ IF open THEN UNCHANGED <<open, q, req>> ELSE Drain(q, Held(waiting) \/ down, req)

Next == \/ \E who \in {"person", "peer"} : Send(who)
        \/ Answer
        \/ \E kind \in {"model", "account"} : Limit(kind) \/ Choose(kind, FALSE)
        \/ Choose("account", TRUE)
        \/ Left \/ Stop \/ EndStop
Spec == Init /\ [][Next]_vars

TypeOK == /\ open \in BOOLEAN /\ doomed \in BOOLEAN /\ waiting \in {"no", "model", "account"} /\ stopped \in BOOLEAN /\ limited \in BOOLEAN
          /\ down \in BOOLEAN /\ req \in {"no", "person", "peer"}
          /\ Len(q) <= MaxQueue + 1 /\ \A i \in 1..Len(q) : q[i] \in {"person", "peer", "go"}
\* Nothing opens on the limited model.
WaitingIsIdle == Held(waiting) => ~open
\* With no account left nothing opens until it may do better: what waits is not spent on the same refusal.
DownIsIdle == down => ~open
\* A choice made, a stop or an answer ends it for good: it waits only for a limit that came after.
EndedForGood == Held(waiting) => limited
\* Nothing is left waiting once nothing holds it.
GoesOn == ~open /\ ~Held(waiting) /\ ~stopped /\ ~down => q = <<>>
\* Work that a limit cut goes on with the choice made.
CutGoesOn == owed => Held(waiting)
\* And nexus still has that work's own request, for a harness that has none of the conversation.
RequestKnown == (open /\ ~doomed) \/ owed => req # "no"
=============================================================================
