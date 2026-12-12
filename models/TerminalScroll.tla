------------------------- MODULE TerminalScroll -------------------------
EXTENDS Integers, Sequences
CONSTANTS Capacity, Limit, Fault
VARIABLES live, history, anchors
vars == <<live, history, anchors>>
Readers == 1..2
Oldest(n) == IF n > Capacity THEN n - Capacity ELSE 0
Top(n, a) == IF a >= n THEN n ELSE IF a < Oldest(n) THEN Oldest(n) ELSE a
Rows(n, a) == <<Top(n, a), Top(n, a) + 1>>

Init == /\ live = 0 /\ history = <<>> /\ anchors = [i \in Readers |-> Limit]
Output ==
    /\ live < Limit
    /\ live' = live + 1
    /\ history' = Append(IF Len(history) = Capacity THEN Tail(history) ELSE history, live)
    /\ UNCHANGED anchors
Read(i, a) ==
    /\ a \in (0..(live - 1)) \cup {Limit}
    /\ anchors' = [anchors EXCEPT ![i] = a]
    /\ UNCHANGED <<live, history>>
Next == Output \/ (\E i \in Readers, a \in 0..Limit : Read(i, a))
Spec == Init /\ [][Next]_vars

\* Physical order is retained rows followed by the two rows of the live screen.
Page(a) == LET buffer == history \o <<live, live + 1>>
               first == Top(live, a) - Oldest(live) + 1
               start == IF Fault /\ a < Oldest(live) THEN first + 1 ELSE first
           IN SubSeq(buffer, start, start + 1)
PageCorrect == /\ Len(history) <= Capacity
               /\ \A i \in Readers : Page(anchors[i]) = Rows(live, anchors[i])
=========================================================================
