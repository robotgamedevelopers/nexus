----------------------------- MODULE AnswerRoom -----------------------------
(***************************************************************************)
(* The memory the large answers of outbound calls share (row 1.11;         *)
(* app/outbound/answer_room.h, RoomQueue). A call asks for what its answer *)
(* costs and is in, or waits; when one leaves, those whose turn it is go   *)
(* in, one after another, while they fit. The turn is of the waiting call  *)
(* whose AI holds the least, the earliest of those, and nobody passes it.  *)
(* One that is larger than the whole room goes in when nothing is held. A  *)
(* waiting call whose time is up leaves as well.                           *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Ais, Sizes, MaxCalls, Room, Fault

ASSUME Fault \in {"none", "over", "lost", "in_order_only"}

VARIABLES next, ai, size, st

vars == <<next, ai, size, st>>

Calls == 1..MaxCalls
DefaultAi == CHOOSE a \in Ais : TRUE

In(s) == {c \in Calls : s[c] = "in"}
Waiting(s) == {c \in Calls : s[c] = "waiting"}

RECURSIVE SumOf(_, _)
SumOf(set, sz) == IF set = {} THEN 0 ELSE LET c == CHOOSE x \in set : TRUE IN sz[c] + SumOf(set \ {c}, sz)

HeldBy(s, a, who, sz) == SumOf({c \in In(s) : who[c] = a}, sz)

TypeOK ==
    /\ next \in 0..MaxCalls
    /\ ai \in [Calls -> Ais]
    /\ size \in [Calls -> Sizes \cup {0}]
    /\ st \in [Calls -> {"unused", "waiting", "in", "gone"}]

Init ==
    /\ next = 0
    /\ ai = [c \in Calls |-> DefaultAi]
    /\ size = [c \in Calls |-> 0]
    /\ st = [c \in Calls |-> "unused"]

\* Whether it is waiting call c's turn in state s.
Turn(s, c, who, sz) ==
    \A k \in Waiting(s) :
        IF Fault = "in_order_only" THEN c <= k
        ELSE \/ HeldBy(s, who[c], who, sz) < HeldBy(s, who[k], who, sz)
             \/ HeldBy(s, who[c], who, sz) = HeldBy(s, who[k], who, sz) /\ c <= k

Fits(s, c, sz) == In(s) = {} \/ SumOf(In(s), sz) + sz[c] <= Room \/ Fault = "over"

RECURSIVE Settle(_, _, _)
Settle(s, who, sz) ==
    IF Waiting(s) = {} THEN s
    ELSE LET c == CHOOSE k \in Waiting(s) : Turn(s, k, who, sz) IN
         IF Fits(s, c, sz) THEN Settle([s EXCEPT ![c] = "in"], who, sz) ELSE s

Ask(a, n) ==
    /\ next < MaxCalls
    /\ next' = next + 1
    /\ ai' = [ai EXCEPT ![next + 1] = a]
    /\ size' = [size EXCEPT ![next + 1] = n]
    /\ st' = Settle([st EXCEPT ![next + 1] = "waiting"], ai', size')

Leave(c) ==
    /\ st[c] \in {"in", "waiting"}
    /\ LET s == [st EXCEPT ![c] = "gone"] IN st' = IF Fault = "lost" THEN s ELSE Settle(s, ai, size)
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
        /\ \E c \in Waiting(st) : Turn(st, c, ai, size) /\ SumOf(In(st), size) + size[c] > Room

\* A call goes in before one that goes on waiting only if its AI held no more, and, of one AI, only if it asked first.
StayedBy(a) == SumOf({c \in Calls : st[c] = "in" /\ st'[c] = "in" /\ ai[c] = a}, size)
TakesTurns ==
    [][\A c, k \in Calls : (st[c] = "waiting" /\ st'[c] = "in" /\ st[k] = "waiting" /\ st'[k] = "waiting") =>
          /\ StayedBy(ai[c]) <= HeldBy(st', ai[k], ai, size)
          /\ ai[k] = ai[c] => c < k]_vars
=============================================================================
