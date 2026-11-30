---------------------------- MODULE QueueFrames ----------------------------
(***************************************************************************)
(* How a session's queue reaches a window in frames (src/sync/pacer.h,     *)
(* src/sync/sessions.cpp queueRun, src/link/mosh_link.cpp ServerSession).  *)
(*                                                                         *)
(* The server's queue holds any number of prompts (sync/hub.h Limits), and *)
(* mosh carries a state as one diff that its receiver refuses past one     *)
(* frame (sync/codec.h kMaxDiffBytes). Here a prompt is one unit and a     *)
(* frame carries at most Frame of them. The server queues prompts at the   *)
(* end (Enqueue) and its AI takes the oldest (Take). mosh's sender keeps   *)
(* the states it sent, from the one the window acknowledged (`sent`, each  *)
(* with mosh's number), and sends a diff to its current state from any one *)
(* of them (Send): a new number when that state is new, the last one's     *)
(* when it is the last sent. A diff of format 7 keeps the run of the queue *)
(* the state it is from holds, and carries only the prompts after it       *)
(* (Cost). The pacer makes the current state: the server's queue cut to    *)
(* what every state in `sent` holds and then as many prompts as one frame *)
(* carries, Frame of them, or all there are (Steps). A diff on the wire    *)
(* may be lost (Drop, at most                                              *)
(* MaxLoss times), arrive after a later one (it is then stale, and the     *)
(* window ignores it), or arrive (Deliver: the window holds its state, and *)
(* a frame past Frame is refused, as mosh refuses one). The window's       *)
(* acknowledgement reaches the sender (Ack: it drops the states before     *)
(* it). A link may be lost and made again from mosh's empty state 0        *)
(* (Reconnect).                                                            *)
(*                                                                         *)
(* Safety: every diff on the wire fits one frame (FrameFits); the window's *)
(* queue is always prompts in the order queued, none skipped (InOrder),    *)
(* and none it was never sent (NothingInvented). Liveness: once the server *)
(* stops changing, the window holds its queue whole (Converges).           *)
(*                                                                         *)
(* Not modelled: the rest of a state (bounded by the hub's limits, and     *)
(* measured by the pacer beside the queue); prompts' sizes (each counts    *)
(* one); several sessions (the pacer takes them in order, each like this   *)
(* one); mosh's timers, fragments and crypto. Reversed witnesses:          *)
(* WQueueFramesUnpaced (the state sent as the server holds it, main before *)
(* the pacer) and WQueueFramesWhole (a diff that sends a changed queue     *)
(* whole, format 6's, under a pacer that counts runs) each break           *)
(* FrameFits.                                                              *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    Prompts,    \* how many prompts the server queues, in all
    Frame,      \* the most prompts one diff carries
    MaxTakes,   \* how many prompts the AI takes, in all
    MaxLinks,   \* how many times the link is made again
    MaxLoss,    \* how many diffs the wire loses
    MaxFlight   \* the most diffs on the wire at once

ASSUME Frame >= 1 /\ Prompts >= 0 /\ MaxTakes >= 0 /\ MaxLinks >= 0 /\ MaxLoss >= 0 /\ MaxFlight >= 1

VARIABLES
    q,          \* the server's queue: prompt numbers, oldest first
    made,       \* how many prompts the server has queued
    taken,      \* how many it has taken
    sent,       \* mosh's sender: the states it may diff from, [num, q], the acknowledged one first, the last sent last
    flight,     \* diffs on the wire: [old, new, q, cost], from state old to state new (whose queue is q), carrying cost
    rnum,       \* the number of the newest state the window holds
    rq,         \* that state's queue
    links,      \* how many times the link was made again
    lost        \* how many diffs the wire lost

vars == <<q, made, taken, sent, flight, rnum, rq, links, lost>>

Min(a, b) == IF a < b THEN a ELSE b
Max(S) == CHOOSE x \in S : \A y \in S : x >= y
MinOf(S) == CHOOSE x \in S : \A y \in S : x <= y
Range(s) == {s[i] : i \in DOMAIN s}

\* The run of `had` that `now` starts with, as sync::queueRun finds it: the most leading prompts of `now` that `had`
\* holds in a row.
Keep(had, now) ==
    LET starts == {j \in 1 .. Len(had) : Len(now) > 0 /\ had[j] = now[1]}
    IN IF starts = {} THEN 0
       ELSE LET j == CHOOSE x \in starts : TRUE    \* a prompt is queued once, so there is one
            IN Max({k \in 1 .. Min(Len(had) - j + 1, Len(now)) : \A i \in 1 .. k : had[j + i - 1] = now[i]})

\* The prompts a diff from a state whose queue is `had` to one whose queue is `now` carries (format 7): none when the
\* queue did not change, else those after the run it keeps.
Cost(had, now) == IF had = now THEN 0 ELSE Len(now) - Keep(had, now)

\* Format 6's: a changed queue goes whole.
WholeCost(had, now) == IF had = now THEN 0 ELSE Len(now)

\* What every state the sender may diff from holds of the server's queue already.
Base == MinOf({IF s.q = q THEN Len(q) ELSE Keep(s.q, q) : s \in Range(sent)})

\* The pacer's step: the server's queue cut to what every state the sender may diff from holds and the Frame prompts
\* after it, as many as one frame carries (a set of one, so that a witness can offer others).
Steps == {SubSeq(q, 1, Min(Len(q), Base + Frame))}

Last == sent[Len(sent)]

TypeOK ==
    /\ q \in Seq(1 .. Prompts)
    /\ made \in 0 .. Prompts
    /\ taken \in 0 .. MaxTakes
    /\ sent \in Seq([num : Nat, q : Seq(1 .. Prompts)]) /\ Len(sent) >= 1
    /\ \A p \in flight : p.old \in Nat /\ p.new \in Nat /\ p.q \in Seq(1 .. Prompts) /\ p.cost \in Nat
    /\ rnum \in Nat
    /\ rq \in Seq(1 .. Prompts)
    /\ links \in 0 .. MaxLinks
    /\ lost \in 0 .. MaxLoss

Init ==
    /\ q = <<>>
    /\ made = 0
    /\ taken = 0
    /\ sent = << [num |-> 0, q |-> <<>>] >>
    /\ flight = {}
    /\ rnum = 0
    /\ rq = <<>>
    /\ links = 0
    /\ lost = 0

Enqueue ==
    /\ made < Prompts
    /\ made' = made + 1
    /\ q' = Append(q, made + 1)
    /\ UNCHANGED <<taken, sent, flight, rnum, rq, links, lost>>

Take ==
    /\ taken < MaxTakes
    /\ Len(q) > 0
    /\ q' = Tail(q)
    /\ taken' = taken + 1
    /\ UNCHANGED <<made, sent, flight, rnum, rq, links, lost>>

\* mosh sends the step `st` as a diff from the state sent[i]; C is the diff's cost.
SendWith(i, st, C(_, _)) ==
    LET fresh == st # Last.q
        num == IF fresh THEN Last.num + 1 ELSE Last.num
    IN /\ Cardinality(flight) < MaxFlight
       /\ flight' = flight \cup {[old |-> sent[i].num, new |-> num, q |-> st, cost |-> C(sent[i].q, st)]}
       /\ sent' = IF fresh THEN Append(sent, [num |-> num, q |-> st]) ELSE sent
       /\ UNCHANGED <<q, made, taken, rnum, rq, links, lost>>

\* The window takes a diff to a state newer than the one it holds; mosh refuses one past a frame.
Deliver(p) ==
    /\ p \in flight
    /\ p.new > rnum
    /\ p.cost <= Frame
    /\ rnum' = p.new
    /\ rq' = p.q
    /\ flight' = flight \ {p}
    /\ UNCHANGED <<q, made, taken, sent, links, lost>>

\* A diff lost on the wire, or one that arrives stale (no newer than what the window holds) and is ignored.
Drop(p) ==
    /\ p \in flight
    /\ p.new > rnum => lost < MaxLoss
    /\ flight' = flight \ {p}
    /\ lost' = IF p.new > rnum THEN lost + 1 ELSE lost
    /\ UNCHANGED <<q, made, taken, sent, rnum, rq, links>>

\* The window's acknowledgement of the state it holds: the sender drops every state before it.
Ack ==
    \E i \in 2 .. Len(sent) :
        /\ sent[i].num = rnum
        /\ sent' = SubSeq(sent, i, Len(sent))
        /\ UNCHANGED <<q, made, taken, flight, rnum, rq, links, lost>>

\* The link made again: both ends from mosh's empty state 0.
Reconnect ==
    /\ links < MaxLinks
    /\ links' = links + 1
    /\ sent' = << [num |-> 0, q |-> <<>>] >>
    /\ flight' = {}
    /\ rnum' = 0
    /\ rq' = <<>>
    /\ UNCHANGED <<q, made, taken, lost>>

Send == \E i \in 1 .. Len(sent), st \in Steps : SendWith(i, st, Cost)

Next ==
    \/ Enqueue
    \/ Take
    \/ Send
    \/ \E p \in flight : Deliver(p) \/ Drop(p)
    \/ Ack
    \/ Reconnect

Fairness ==
    /\ WF_vars(Send)
    /\ WF_vars(\E p \in flight : Deliver(p))
    /\ WF_vars(\E p \in flight : p.new <= rnum /\ Drop(p))
    /\ WF_vars(Ack)

Spec == Init /\ [][Next]_vars /\ Fairness

\* Every diff on the wire fits one frame.
FrameFits == \A p \in flight : p.cost <= Frame

\* The window's queue is prompts in the order the server queued them, none skipped.
InOrder == \A i \in 1 .. Len(rq) - 1 : rq[i + 1] = rq[i] + 1

\* And none the server never queued.
NothingInvented == Range(rq) \subseteq 1 .. made

\* Once the server stops changing, the window holds its queue whole.
Converges == <>[](rq = q)

=============================================================================
