----------------------------- MODULE AnswerRoom -----------------------------
(***************************************************************************)
(* The memory the large answers of outbound calls share (row 1.11;         *)
(* app/outbound/answer_room.h, RoomQueue). A call asks for what its answer *)
(* costs and is in, or waits; when one leaves, those whose turn it is go   *)
(* in, one after another, while they fit. The turn is of the waiting call  *)
(* whose AI holds the least, of those the AI let in longest ago, and of its *)
(* calls the earliest; nobody passes it.                                   *)
(* One that is larger than the whole room goes in when nothing is held. A  *)
(* waiting call whose time is up leaves as well.                           *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Ais, Sizes, MaxCalls, Room, Fault

ASSUME Fault \in {"none", "over", "lost", "in_order_only", "ties_by_age"}

VARIABLES next, ai, size,
          s  \* st: what each call is; last: each AI's last turn; turns: how many there were

st == s.st
last == s.last
vars == <<next, ai, size, s>>

Calls == 1..MaxCalls
DefaultAi == CHOOSE a \in Ais : TRUE

In(t) == {c \in Calls : t[c] = "in"}
Waiting(t) == {c \in Calls : t[c] = "waiting"}

RECURSIVE SumOf(_, _)
SumOf(set, sz) == IF set = {} THEN 0 ELSE LET c == CHOOSE x \in set : TRUE IN sz[c] + SumOf(set \ {c}, sz)

HeldBy(t, a, who, sz) == SumOf({c \in In(t) : who[c] = a}, sz)

TypeOK ==
    /\ next \in 0..MaxCalls
    /\ ai \in [Calls -> Ais]
    /\ size \in [Calls -> Sizes \cup {0}]
    /\ st \in [Calls -> {"unused", "waiting", "in", "gone"}]
    /\ last \in [Ais -> 0..MaxCalls]
    /\ s.turns \in 0..MaxCalls

Init ==
    /\ next = 0
    /\ ai = [c \in Calls |-> DefaultAi]
    /\ size = [c \in Calls |-> 0]
    /\ s = [st |-> [c \in Calls |-> "unused"], last |-> [a \in Ais |-> 0], turns |-> 0]

\* Whether it is waiting call c's turn in state t.
Turn(t, c, who, sz) ==
    \A k \in Waiting(t.st) :
        LET hc == HeldBy(t.st, who[c], who, sz)
            hk == HeldBy(t.st, who[k], who, sz)
            lc == IF Fault = "ties_by_age" THEN 0 ELSE t.last[who[c]]
            lk == IF Fault = "ties_by_age" THEN 0 ELSE t.last[who[k]]
        IN IF Fault = "in_order_only" THEN c <= k
           ELSE hc < hk \/ (hc = hk /\ (lc < lk \/ (lc = lk /\ c <= k)))

Fits(t, c, sz) == In(t.st) = {} \/ SumOf(In(t.st), sz) + sz[c] <= Room \/ Fault = "over"

RECURSIVE Settle(_, _, _)
Settle(t, who, sz) ==
    IF Waiting(t.st) = {} THEN t
    ELSE LET c == CHOOSE k \in Waiting(t.st) : Turn(t, k, who, sz) IN
         IF Fits(t, c, sz)
         THEN Settle([st |-> [t.st EXCEPT ![c] = "in"], last |-> [t.last EXCEPT ![who[c]] = t.turns + 1],
                      turns |-> t.turns + 1], who, sz)
         ELSE t

Ask(a, n) ==
    /\ next < MaxCalls
    /\ next' = next + 1
    /\ ai' = [ai EXCEPT ![next + 1] = a]
    /\ size' = [size EXCEPT ![next + 1] = n]
    /\ s' = Settle([s EXCEPT !.st[next + 1] = "waiting"], ai', size')

Leave(c) ==
    /\ st[c] \in {"in", "waiting"}
    /\ LET t == [s EXCEPT !.st[c] = "gone"] IN s' = IF Fault = "lost" THEN t ELSE Settle(t, ai, size)
    /\ UNCHANGED <<next, ai, size>>

Next ==
    \/ \E a \in Ais, n \in Sizes : Ask(a, n)
    \/ \E c \in Calls : Leave(c)
    \/ next = MaxCalls /\ (\A c \in Calls : st[c] = "gone") /\ UNCHANGED vars

Spec == Init /\ [][Next]_vars

\* What is held fits the room, or is one answer alone.
WithinRoom == SumOf(In(st), size) <= Room \/ Cardinality(In(st)) = 1

\* While a call waits, the one whose turn it is does not fit: something is held, and its leaving wakes the next.
WaitsOnlyForRoom ==
    Waiting(st) # {} =>
        /\ In(st) # {}
        /\ \E c \in Waiting(st) : Turn(s, c, ai, size) /\ SumOf(In(st), size) + size[c] > Room

\* A call goes in before one that goes on waiting only if its AI held no more; if as much, only if its AI's last turn
\* was not the later one; and, of one AI, only if it asked first.
StayedBy(a) == SumOf({c \in Calls : st[c] = "in" /\ st'[c] = "in" /\ ai[c] = a}, size)
TakesTurns ==
    [][\A c, k \in Calls : (st[c] = "waiting" /\ st'[c] = "in" /\ st[k] = "waiting" /\ st'[k] = "waiting") =>
          /\ StayedBy(ai[c]) <= HeldBy(st', ai[k], ai, size)
          /\ (ai[k] # ai[c] /\ StayedBy(ai[c]) = HeldBy(st', ai[k], ai, size)) => last[ai[c]] <= last'[ai[k]]
          /\ ai[k] = ai[c] => c < k]_vars
=============================================================================
