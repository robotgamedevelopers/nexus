---------------------------- MODULE AppModelLimit ----------------------------
(* A session whose model is at its own limit (app/drivers/model_limit.h): no   *)
(* turn opens until the person chooses another model, stops the AI, or the     *)
(* limit is otherwise over, and what came meanwhile waits in the queue, in     *)
(* order. "person" and "peer" are whose a queued prompt is: a stop keeps the   *)
(* other AIs' alone. Left out: a hold for a missing login, credits and the    *)
(* harness's own wakes, whose turns open through the same one gate (sessions.cpp *)
(* open_turn_internal) and are app_drivers_model_limit's to test.              *)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueue,
          Fault    \* "none"; "drain": the limit's turn end opens the next; "stophides": a stop only hides the choice;
                   \* "stuck": the choice does not open what waited

VARIABLES
    open,       \* a turn is open
    doomed,     \* and the person has stopped it
    waiting,    \* the person's choice is waited for
    stopped,    \* the person stopped the AI
    q,          \* what waits
    limited     \* a turn has ended at the limit since the person last chose or stopped, or the AI answered

vars == <<open, doomed, waiting, stopped, q, limited>>

Init == open = FALSE /\ doomed = FALSE /\ waiting = FALSE /\ stopped = FALSE /\ q = <<>> /\ limited = FALSE

\* No turn is open: the next one opens, unless something holds it.
Drain(queue, held) ==
    IF held \/ queue = <<>> THEN open' = FALSE /\ q' = queue ELSE open' = TRUE /\ q' = Tail(queue)

Send(who) ==
    /\ Len(q) < MaxQueue
    /\ UNCHANGED <<waiting, limited>>
    /\ IF stopped /\ who = "peer"
       THEN q' = Append(q, who) /\ UNCHANGED <<open, doomed, stopped>>
       ELSE IF stopped      \* the person's prompt ends the stop and goes first
       THEN /\ stopped' = FALSE /\ UNCHANGED doomed
            /\ IF open \/ waiting THEN q' = <<who>> \o q /\ UNCHANGED open ELSE open' = TRUE /\ UNCHANGED q
       ELSE /\ UNCHANGED <<stopped, doomed>>
            /\ IF open \/ waiting THEN q' = Append(q, who) /\ UNCHANGED open ELSE open' = TRUE /\ UNCHANGED q

Answer ==
    /\ open /\ doomed' = FALSE /\ waiting' = FALSE /\ limited' = FALSE
    /\ Drain(q, stopped) /\ UNCHANGED stopped

Limit ==
    /\ open /\ doomed' = FALSE /\ waiting' = (waiting \/ ~doomed) /\ limited' = (limited \/ ~doomed)
    /\ Drain(q, stopped \/ (waiting' /\ Fault # "drain")) /\ UNCHANGED stopped

Choose ==
    /\ waiting' = FALSE /\ limited' = FALSE /\ UNCHANGED <<stopped, doomed>>
    /\ IF waiting /\ ~open /\ Fault # "stuck" THEN Drain(q, stopped) ELSE UNCHANGED <<open, q>>

Stop ==
    /\ stopped' = TRUE /\ doomed' = open /\ limited' = FALSE /\ UNCHANGED open
    /\ waiting' = (Fault = "stophides" /\ waiting)
    /\ q' = SelectSeq(q, LAMBDA who : who = "peer")

\* The person prompted another of the AI's sessions: this one's stop is over too.
EndStop ==
    /\ stopped /\ stopped' = FALSE /\ UNCHANGED <<doomed, waiting, limited>>
    /\ IF open THEN UNCHANGED <<open, q>> ELSE Drain(q, waiting)

Next == (\E who \in {"person", "peer"} : Send(who)) \/ Answer \/ Limit \/ Choose \/ Stop \/ EndStop
Spec == Init /\ [][Next]_vars

TypeOK == /\ open \in BOOLEAN /\ doomed \in BOOLEAN /\ waiting \in BOOLEAN /\ stopped \in BOOLEAN /\ limited \in BOOLEAN
          /\ Len(q) <= MaxQueue /\ \A i \in 1..Len(q) : q[i] \in {"person", "peer"}
\* Nothing opens on the limited model.
WaitingIsIdle == waiting => ~open
\* A choice made, a stop or an answer ends it for good: it waits only for a limit that came after.
EndedForGood == waiting => limited
\* Nothing is left waiting once nothing holds it.
GoesOn == ~open /\ ~waiting /\ ~stopped => q = <<>>
=============================================================================
