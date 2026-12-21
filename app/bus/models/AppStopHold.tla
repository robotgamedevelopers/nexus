---------------------------- MODULE AppStopHold ----------------------------
(* Stop and stay stopped in v2 (app/common/stop_rule.h; v1 #1272, #1295 and   *)
(* v1 models/StopGrey.tla). One AI. The person's stop is the blank slate: the *)
(* AI is stopped, its own wakes and the person's queued prompts are dropped,  *)
(* other AIs' mail is held. While stopped nothing but the person opens a      *)
(* turn; the person's prompt ends the stop and goes first; held mail is never *)
(* lost. The pip shows at work only while a turn runs, or while work waits    *)
(* and the AI is not stopped (PendingShows).                                  *)
(* Fault "StopNotRecorded" (BusFault::StopNotRecorded) drops the record of    *)
(* the stop: NoTurnWhileStopped must fail.                                    *)
EXTENDS Naturals, Sequences

CONSTANTS MaxMsgs, Fault

VARIABLES stopped,    \* the person stopped the AI (BusState.stopped)
          personStop, \* the stop the person made, whatever is recorded
          inbox,      \* what waits for the AI, in order: "peer", "own", "person"
          turn,       \* "none", or who opened the running turn
          sent,       \* peer messages sent so far
          given,      \* peer messages given to a turn so far
          personNext  \* the person prompted out of a stop; their prompt is next

vars == <<stopped, personStop, inbox, turn, sent, given, personNext>>

Kinds == {"peer", "own", "person"}

Count(s, k) == Len(SelectSeq(s, LAMBDA x : x = k))

Init == /\ stopped = FALSE /\ personStop = FALSE /\ inbox = << >> /\ turn = "none"
        /\ sent = 0 /\ given = 0 /\ personNext = FALSE

\* Another AI sends; held while stopped, never refused.
PeerSend == /\ sent < MaxMsgs /\ Len(inbox) < MaxMsgs
            /\ inbox' = Append(inbox, "peer") /\ sent' = sent + 1
            /\ UNCHANGED <<stopped, personStop, turn, given, personNext>>

\* A wake the AI set for itself fires (only while it may: its wakes were cancelled by the stop).
OwnWake == /\ ~personStop /\ Len(inbox) < MaxMsgs
           /\ inbox' = Append(inbox, "own")
           /\ UNCHANGED <<stopped, personStop, turn, sent, given, personNext>>

\* The person queues a prompt behind a running turn.
PersonQueue == /\ turn # "none" /\ ~personStop /\ Len(inbox) < MaxMsgs
               /\ inbox' = Append(inbox, "person")
               /\ UNCHANGED <<stopped, personStop, turn, sent, given, personNext>>

\* The blank slate: stopped first, the turn interrupted, only other AIs' mail kept.
Stop == /\ personStop' = TRUE
        /\ stopped' = (Fault # "StopNotRecorded")
        /\ inbox' = SelectSeq(inbox, LAMBDA x : x = "peer")
        /\ turn' = "none"
        /\ personNext' = FALSE
        /\ UNCHANGED <<sent, given>>

\* The person prompts: the stop ends, and their prompt opens the next turn, first.
PersonPrompt == /\ personStop' = FALSE /\ stopped' = FALSE
                /\ IF turn = "none"
                     THEN /\ turn' = "person" /\ inbox' = inbox /\ personNext' = FALSE
                     ELSE /\ Len(inbox) < MaxMsgs
                          /\ turn' = turn /\ inbox' = <<"person">> \o inbox /\ personNext' = personStop
                /\ UNCHANGED <<sent, given>>

\* The engine opens a turn from what waits, as the bus and drivers let it (stop_rule opensByItself).
Open == /\ turn = "none" /\ Len(inbox) > 0 /\ ~stopped
        /\ turn' = Head(inbox) /\ inbox' = Tail(inbox)
        /\ given' = IF Head(inbox) = "peer" THEN given + 1 ELSE given
        /\ personNext' = FALSE
        /\ UNCHANGED <<stopped, personStop, sent>>

TurnEnds == /\ turn # "none" /\ turn' = "none"
            /\ UNCHANGED <<stopped, personStop, inbox, sent, given, personNext>>

Next == PeerSend \/ OwnWake \/ PersonQueue \/ Stop \/ PersonPrompt \/ Open \/ TurnEnds

Spec == Init /\ [][Next]_vars

TypeOK == /\ stopped \in BOOLEAN /\ personStop \in BOOLEAN /\ personNext \in BOOLEAN
          /\ \A i \in 1..Len(inbox) : inbox[i] \in Kinds
          /\ turn \in Kinds \cup {"none"} /\ sent \in 0..MaxMsgs /\ given \in 0..MaxMsgs

\* While the person's stop holds, no turn runs but one the person opened.
NoTurnWhileStopped == personStop => turn \in {"none", "person"}

\* Other AIs' mail is never lost: given, or still waiting (held).
PeerNeverLost == sent = given + Count(inbox, "peer")

\* Nothing of the AI's own, or of the person's queue, survives the stop.
BlankSlate == personStop => (Count(inbox, "own") = 0 /\ Count(inbox, "person") = 0)

\* The person's prompt that ended a stop is the next to open.
PersonFirst == personNext => (Len(inbox) > 0 /\ Head(inbox) = "person")

\* The pip (stop_rule pendingShowsWork): what only waits shows at work only while not stopped.
Shown == IF turn # "none" THEN "work" ELSE IF Len(inbox) > 0 /\ ~personStop THEN "work" ELSE "grey"
GreyWhenStoppedAndIdle == (personStop /\ turn = "none") => Shown = "grey"

=============================================================================
