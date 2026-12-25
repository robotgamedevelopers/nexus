---------------------------- MODULE AppModelLimit ----------------------------
(* A session at a limit that another model or account may lift               *)
(* (app/drivers/model_limit.h): no turn opens until another is chosen, by the *)
(* person or by the server, or the limit is otherwise over, and what came      *)
(* meanwhile waits in the queue, in order. The work the limit cut goes on      *)
(* first ("go"). "person" and "peer" are whose a queued prompt is: a stop      *)
(* keeps the other AIs' alone. "account" is an account's limit, on the         *)
(* automatic choice: the server moves the session, or leaves it as it is       *)
(* (Left). Left out: a hold for a missing login, an account's credits and      *)
(* their reset, and the harness's own wakes, whose turns open through the same *)
(* one gate (sessions.cpp open_turn_internal) and are                          *)
(* app_drivers_model_limit's to test.                                          *)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue,
          Fault    \* "none"; "drain": the limit's turn end opens the next; "stophides": a stop only hides the choice;
                   \* "stuck": the choice does not open what waited; "lost": the cut work is not gone on with

VARIABLES
    open,       \* a turn is open
    doomed,     \* and the person has stopped it
    waiting,    \* what is waited for: "no", another "model", another "account"
    owed,       \* ghost: a limit cut work that has not gone on, been answered, stopped or left
    stopped,    \* the person stopped the AI
    q,          \* what waits
    limited     \* a turn has ended at the limit since the person last chose or stopped, or the AI answered

vars == <<open, doomed, waiting, stopped, q, limited, owed>>
Held(w) == w # "no"

Init == open = FALSE /\ doomed = FALSE /\ waiting = "no" /\ stopped = FALSE /\ q = <<>> /\ limited = FALSE /\ owed = FALSE

\* No turn is open: the next one opens, unless something holds it.
Drain(queue, held) ==
    IF held \/ queue = <<>> THEN open' = FALSE /\ q' = queue ELSE open' = TRUE /\ q' = Tail(queue)

Send(who) ==
    /\ Len(q) < MaxQueue
    /\ UNCHANGED <<waiting, limited, owed>>
    /\ IF stopped /\ who = "peer"
       THEN q' = Append(q, who) /\ UNCHANGED <<open, doomed, stopped>>
       ELSE IF stopped      \* the person's prompt ends the stop and goes first
       THEN /\ stopped' = FALSE /\ UNCHANGED doomed
            /\ IF open \/ Held(waiting) THEN q' = <<who>> \o q /\ UNCHANGED open ELSE open' = TRUE /\ UNCHANGED q
       ELSE /\ UNCHANGED <<stopped, doomed>>
            /\ IF open \/ Held(waiting) THEN q' = Append(q, who) /\ UNCHANGED open ELSE open' = TRUE /\ UNCHANGED q

Answer ==
    /\ open /\ doomed' = FALSE /\ waiting' = "no" /\ limited' = FALSE /\ owed' = FALSE
    /\ Drain(q, stopped) /\ UNCHANGED stopped

Limit(kind) ==
    /\ open /\ doomed' = FALSE /\ waiting' = (IF doomed THEN waiting ELSE kind) /\ limited' = (limited \/ ~doomed)
    /\ owed' = (owed \/ ~doomed)
    /\ Drain(q, stopped \/ (Held(waiting') /\ Fault # "drain")) /\ UNCHANGED stopped

\* Another model, or another account, whoever chose it: the cut work goes on, then what waited.
Choose(kind) ==
    /\ limited' = (limited /\ waiting # "no" /\ kind = "model" /\ waiting = "account") /\ UNCHANGED <<stopped, doomed>>
    /\ LET ends == Held(waiting) /\ (kind = "account" \/ waiting = "model") IN
       /\ waiting' = IF ends THEN "no" ELSE waiting
       /\ owed' = (owed /\ (~ends \/ Fault = "lost"))
       /\ IF ends /\ ~open /\ Fault # "stuck"
          THEN Drain((IF Fault = "lost" THEN <<>> ELSE <<"go">>) \o q, stopped) ELSE UNCHANGED <<open, q>>

\* The server found no other account: the session's own is out, as any is.
Left ==
    /\ waiting = "account" /\ waiting' = "no" /\ owed' = FALSE /\ limited' = FALSE
    /\ UNCHANGED <<stopped, doomed>>
    /\ IF open THEN UNCHANGED <<open, q>> ELSE Drain(q, stopped)

Stop ==
    /\ stopped' = TRUE /\ doomed' = open /\ limited' = FALSE /\ owed' = FALSE /\ UNCHANGED open
    /\ waiting' = IF Fault = "stophides" THEN waiting ELSE "no"
    /\ q' = SelectSeq(q, LAMBDA who : who = "peer")

\* The person prompted another of the AI's sessions: this one's stop is over too.
EndStop ==
    /\ stopped /\ stopped' = FALSE /\ UNCHANGED <<doomed, waiting, limited, owed>>
    /\ IF open THEN UNCHANGED <<open, q>> ELSE Drain(q, Held(waiting))

Next == (\E who \in {"person", "peer"} : Send(who)) \/ Answer \/ (\E kind \in {"model", "account"} : Limit(kind) \/ Choose(kind)) \/ Left \/ Stop \/ EndStop
Spec == Init /\ [][Next]_vars

TypeOK == /\ open \in BOOLEAN /\ doomed \in BOOLEAN /\ waiting \in {"no", "model", "account"} /\ stopped \in BOOLEAN /\ limited \in BOOLEAN
          /\ Len(q) <= MaxQueue + 1 /\ \A i \in 1..Len(q) : q[i] \in {"person", "peer", "go"}
\* Nothing opens on the limited model.
WaitingIsIdle == Held(waiting) => ~open
\* A choice made, a stop or an answer ends it for good: it waits only for a limit that came after.
EndedForGood == Held(waiting) => limited
\* Nothing is left waiting once nothing holds it.
GoesOn == ~open /\ ~Held(waiting) /\ ~stopped => q = <<>>
\* Work that a limit cut goes on with the choice made.
CutGoesOn == owed => Held(waiting)
=============================================================================
