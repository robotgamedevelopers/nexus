----------------------------- MODULE FindCursor -----------------------------
\* The find bar's cursor over a growing transcript (src/transcript_find.h). The transcript is a sequence of entries,
\* each with its index on the server (id: one more than the last for an entry that arrives at the end, one less than
\* the first for history that arrives before it) and how many matches of the query it holds (n). The matches run in
\* transcript order, each an entry's id and its ordinal within the entry. The cursor is a match's identity (or none).
\* Entries arrive at the end and, as history, at the front; an entry may go (a withdrawn bus row); the query may change,
\* which changes every entry's count and starts at the configured end. Next and previous wrap only when Wrap.
\*
\* CursorValid: the cursor names a match exactly when there is one. Stable: an entry arriving, at either end, never moves
\* the cursor off its match. Fault "ordinal" keeps the cursor as its place in the list, for the reversed witness.
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS MaxEntries, MaxPer, Start, MaxId, Fault, Oldest, Wrap, Exact

VARIABLES trans, lo, hi, cursor, fresh
vars == <<trans, lo, hi, cursor, fresh>>

NoCursor == [has |-> FALSE, id |-> 0, ord |-> 0]
Entry == [id : Int, n : 0..MaxPer]

TypeOK == /\ trans \in Seq(Entry)
          /\ Len(trans) <= MaxEntries
          /\ cursor \in [has : BOOLEAN, id : Int, ord : Nat]
          /\ fresh \in BOOLEAN

\* The matches of a transcript, in order: <<id, ordinal>>.
RECURSIVE MatchesOf(_)
MatchesOf(t) == IF t = <<>> THEN <<>>
                ELSE [k \in 1..Head(t).n |-> <<Head(t).id, k - 1>>] \o MatchesOf(Tail(t))

Matches == MatchesOf(trans)
Ids(t) == {t[i].id : i \in DOMAIN t}
At(c) == <<c.id, c.ord>>
Cursor(m) == [has |-> TRUE, id |-> m[1], ord |-> m[2]]
\* Whether match a stands after match b (both ids, then ordinals).
After(a, b) == a[1] > b[1] \/ (a[1] = b[1] /\ a[2] > b[2])
Pos(m, ms) == CHOOSE k \in DOMAIN ms : ms[k] = m

\* The cursor after a count over t (TranscriptFind::refresh), with a new query when q.
Recount(t, q) ==
    LET ms == MatchesOf(t)
        old == Matches IN
    /\ trans' = t
    /\ IF ms = <<>> THEN cursor' = NoCursor /\ fresh' = (fresh \/ q)
       ELSE /\ fresh' = FALSE
            /\ cursor' =
                 IF q \/ fresh \/ ~cursor.has THEN Cursor(ms[IF Oldest THEN 1 ELSE Len(ms)])
                 ELSE IF Fault = "ordinal"
                      THEN LET p == IF At(cursor) \in {old[k] : k \in DOMAIN old} THEN Pos(At(cursor), old) ELSE 1
                           IN Cursor(ms[IF p <= Len(ms) THEN p ELSE Len(ms)])
                 ELSE IF \E k \in DOMAIN ms : ms[k] = At(cursor) THEN cursor
                 ELSE IF \E k \in DOMAIN ms : After(ms[k], At(cursor))
                      THEN Cursor(ms[CHOOSE k \in DOMAIN ms : After(ms[k], At(cursor)) /\
                                       \A j \in DOMAIN ms : After(ms[j], At(cursor)) => j >= k])
                 ELSE Cursor(ms[Len(ms)])

Init == /\ trans = <<>>
        /\ lo = Start
        /\ hi = Start - 1
        /\ cursor = NoCursor
        /\ fresh = TRUE

\* Each synthetic unit has a lowercase first match and any remaining matches in capitals (find_walk.cpp).
\* The original folded profile keeps the whole count.
Count(n) == IF Exact /\ n > 0 THEN 1 ELSE n

Arrive(n) == /\ Len(trans) < MaxEntries
             /\ hi < MaxId
             /\ hi' = hi + 1
             /\ UNCHANGED lo
             /\ Recount(Append(trans, [id |-> hi + 1, n |-> Count(n)]), FALSE)

Backfill(n) == /\ Len(trans) < MaxEntries
              /\ lo > 1
              /\ lo' = lo - 1
              /\ UNCHANGED hi
              /\ Recount(<<[id |-> lo - 1, n |-> Count(n)]>> \o trans, FALSE)

Remove(i) == /\ i \in DOMAIN trans
             /\ UNCHANGED <<lo, hi>>
             /\ Recount([k \in 1..Len(trans) - 1 |-> IF k < i THEN trans[k] ELSE trans[k + 1]], FALSE)

Requery(counts) == /\ counts \in [DOMAIN trans -> 0..MaxPer]
                   /\ UNCHANGED <<lo, hi>>
                   /\ Recount([k \in DOMAIN trans |-> [id |-> trans[k].id, n |-> Count(counts[k])]], TRUE)

Step(d) == /\ cursor.has
           /\ LET ms == Matches
                  p == Pos(At(cursor), ms)
                  q == IF d > 0 THEN (IF p = Len(ms) THEN (IF Wrap THEN 1 ELSE p) ELSE p + 1)
                       ELSE (IF p = 1 THEN (IF Wrap THEN Len(ms) ELSE p) ELSE p - 1) IN
              cursor' = Cursor(ms[q])
           /\ UNCHANGED <<trans, lo, hi, fresh>>

Next == \/ \E n \in 0..MaxPer : Arrive(n) \/ Backfill(n)
        \/ \E i \in 1..MaxEntries : Remove(i)
        \/ \E c \in [DOMAIN trans -> 0..MaxPer] : Requery(c)
        \/ Step(1) \/ Step(-1)

Spec == Init /\ [][Next]_vars

CursorValid == /\ cursor.has <=> Len(Matches) > 0
               /\ cursor.has => \E k \in DOMAIN Matches : Matches[k] = At(cursor)

\* An entry arriving at either end leaves the cursor on its match.
Stable == [][(cursor.has /\ (\E n \in 0..MaxPer : Arrive(n) \/ Backfill(n))) => cursor' = cursor]_vars
=============================================================================
