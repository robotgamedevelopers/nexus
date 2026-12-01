------------------------------- MODULE BusHold -------------------------------
(***************************************************************************)
(* A bus message to an AI whose person has prompts queued, or with work   *)
(* waiting for a turn (src/sync/hub.cpp Hub::deliverBus, serveMail, give). *)
(*                                                                         *)
(* The owner's ruling (2026-11-30): no message is ever refused for how    *)
(* many wait or how big they are. So a message that finds the person's    *)
(* queue, a message held before it, or a prompt waiting for a turn is held *)
(* in the session's held mail, durable with its receipt, and the sender's *)
(* receipt says it is queued. A held message is given to the AI only when  *)
(* nothing of the person's is queued and nothing waits for a turn: the     *)
(* person's prompts go ahead of every peer message that came after them,   *)
(* and at most one peer message waits for a turn at a time, so the        *)
(* driver's record (its waiting list, written whole) never grows with the  *)
(* mail. A release is one store record: the message given (its Bus entry  *)
(* and the driver's change) and the held list's oldest gone, together.     *)
(*                                                                         *)
(*   Queue(p)   the person queues prompt p (session.queue)                 *)
(*   Send(m)    a peer sends m: held, or given at once (steered into an    *)
(*              open turn, or waiting for the next)                        *)
(*   Release    serveMail gives the oldest held message                    *)
(*   Finish     (twostep only) the second record of a split release        *)
(*   Take       the supervisor takes the queue's oldest into waiting       *)
(*   Start      a turn opens on the oldest waiting                         *)
(*   End        the open turn ends                                         *)
(*   Restart    the server restarts: an open turn is cut, and a record not *)
(*              yet written is lost                                        *)
(*                                                                         *)
(* Fault, for the reversed witnesses: "refuse" refuses a send behind the   *)
(* queue (main before the hold: nothing retried a native send); "jump"     *)
(* releases with the person's prompts queued; "pile" releases with a       *)
(* prompt waiting; "twostep" gives and releases in two records.            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Mail, Prompts, Fault

None == "none"

VARIABLES queue, held, waiting, turn, given, order, lost, half

vars == <<queue, held, waiting, turn, given, order, lost, half>>

Range(s) == {s[i] : i \in DOMAIN s}
Pos(s, x) == CHOOSE i \in DOMAIN s : s[i] = x

TypeOK == /\ queue \in Seq(Prompts)
          /\ held \in Seq(Mail)
          /\ waiting \in Seq(Mail \cup Prompts)
          /\ turn \in BOOLEAN
          /\ given \in Seq(Mail \cup Prompts)
          /\ order \in Seq(Mail \cup Prompts)
          /\ lost \subseteq Mail
          /\ half \in Mail \cup {None}

Init == /\ queue = <<>> /\ held = <<>> /\ waiting = <<>> /\ turn = FALSE
        /\ given = <<>> /\ order = <<>> /\ lost = {} /\ half = None

\* What a message is given as: steered into the open turn (the AI reads it at its next tool boundary), or the next
\* prompt waiting for a turn.
Give(m) == IF turn THEN /\ given' = Append(given, m) /\ UNCHANGED waiting
           ELSE /\ waiting' = Append(waiting, m) /\ UNCHANGED given

Ahead == IF Fault = "jump" THEN held # <<>> \/ waiting # <<>>
         ELSE IF Fault = "pile" THEN queue # <<>> \/ held # <<>>
         ELSE queue # <<>> \/ held # <<>> \/ waiting # <<>>

Queue(p) == /\ p \notin Range(order)
            /\ queue' = Append(queue, p) /\ order' = Append(order, p)
            /\ UNCHANGED <<held, waiting, turn, given, lost, half>>

Send(m) == /\ m \notin Range(order)
           /\ order' = Append(order, m)
           /\ IF Fault = "refuse" /\ queue # <<>>
                 THEN /\ lost' = lost \cup {m} /\ UNCHANGED <<held, waiting, given>>
              ELSE IF Ahead
                 THEN /\ held' = Append(held, m) /\ UNCHANGED <<waiting, given, lost>>
              ELSE /\ Give(m) /\ UNCHANGED <<held, lost>>
           /\ UNCHANGED <<queue, turn, half>>

ReleaseOk == IF Fault = "jump" THEN waiting = <<>>
             ELSE IF Fault = "pile" THEN queue = <<>>
             ELSE queue = <<>> /\ waiting = <<>>

Release == /\ held # <<>> /\ half = None /\ ReleaseOk
           /\ Give(Head(held))
           /\ IF Fault = "twostep" THEN /\ half' = Head(held) /\ UNCHANGED held
              ELSE /\ held' = Tail(held) /\ UNCHANGED half
           /\ UNCHANGED <<queue, turn, order, lost>>

Finish == /\ half # None
          /\ held' = Tail(held) /\ half' = None
          /\ UNCHANGED <<queue, waiting, turn, given, order, lost>>

Take == /\ ~turn /\ waiting = <<>> /\ queue # <<>>
        /\ waiting' = <<Head(queue)>> /\ queue' = Tail(queue)
        /\ UNCHANGED <<held, turn, given, order, lost, half>>

Start == /\ ~turn /\ waiting # <<>>
         /\ given' = Append(given, Head(waiting)) /\ waiting' = Tail(waiting) /\ turn' = TRUE
         /\ UNCHANGED <<queue, held, order, lost, half>>

End == /\ turn /\ turn' = FALSE
       /\ UNCHANGED <<queue, held, waiting, given, order, lost, half>>

Restart == /\ turn' = FALSE /\ half' = None
           /\ UNCHANGED <<queue, held, waiting, given, order, lost>>

Next == \/ \E p \in Prompts : Queue(p)
        \/ \E m \in Mail : Send(m)
        \/ Release \/ Finish \/ Take \/ Start \/ End \/ Restart

Spec == Init /\ [][Next]_vars
FairSpec == Spec /\ WF_vars(Release) /\ WF_vars(Take) /\ WF_vars(Start) /\ WF_vars(End) /\ WF_vars(Finish)

\* A message sent is held, waiting or given: never refused, never dropped.
NeverLost == /\ lost = {}
             /\ \A m \in Mail : m \in Range(order) => m \in Range(held) \cup Range(waiting) \cup Range(given)
\* Each message and prompt reaches the AI at most once, across restarts.
NeverTwice == \A i, j \in DOMAIN given : i # j => given[i] # given[j]
\* A person's prompt goes ahead of every peer message that came after it.
PersonFirst == \A p \in Prompts, m \in Mail :
                   (/\ p \in Range(order) /\ m \in Range(order) /\ Pos(order, p) < Pos(order, m)
                    /\ m \in Range(given))
                   => p \in Range(given) /\ Pos(given, p) < Pos(given, m)
\* At most one peer message waits for a turn: the driver's whole-list record never grows with the mail.
OneMailWaits == Cardinality({i \in DOMAIN waiting : waiting[i] \in Mail}) <= 1
\* A held message reaches the AI.
HeldGoesOn == \A m \in Mail : m \in Range(held) ~> m \in Range(given)
=============================================================================
