-------------------------- MODULE EngineTabOrder ---------------------------
(***************************************************************************)
(* The order the person left the AI tabs in, kept across launches          *)
(* (app/engine/tab_order.h TabOrder, over TabStrip::reconcile_roster_tabs; *)
(* v1.0.80's src/tab_order.h and the order part of models/AIStrip.tla).    *)
(* The server lists AIs, in its own order; the person moves tabs; the disk *)
(* takes a write or refuses it; the window ends and starts again.          *)
(*                                                                         *)
(* strip  the AIs' tabs in order       seen   the strip at the last roster *)
(* file   the order on the disk        names  the order the window holds   *)
(* left   ghost: the strip as the person's last move that was written had  *)
(*        it, <<>> for none                                                *)
(* fresh  ghost: the strip was just filled, for the first time in this run *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Ais, Bug

VARIABLES strip, seen, names, file, left, fresh
vars == <<strip, seen, names, file, left, fresh>>

Range(s) == {s[i] : i \in DOMAIN s}
In(s, o) == SelectSeq(s, LAMBDA t : t \in Range(o))
Out(s, o) == SelectSeq(s, LAMBDA t : t \notin Range(o))
Lists == UNION {{s \in [1..n -> Ais] : Cardinality(Range(s)) = n} : n \in 0..Cardinality(Ais)}

\* A list in the kept order, what it does not name after it.
Arranged(l) == In(names, l) \o Out(l, names)

Init == strip = <<>> /\ seen = <<>> /\ names = <<>> /\ file = <<>> /\ left = <<>> /\ fresh = FALSE

Roster(l) == /\ strip' = In(strip, l) \o Out(IF Bug = "ignore" THEN l ELSE Arranged(l), strip)
             /\ seen' = strip'
             /\ fresh' = (strip = <<>>)
             /\ UNCHANGED <<names, left>>
             /\ file' = IF Bug = "rostersaves" THEN strip' ELSE file

Moved(s, i, j) == LET rest == [k \in 1..(Len(s) - 1) |-> IF k < i THEN s[k] ELSE s[k + 1]]
                  IN SubSeq(rest, 1, j - 1) \o <<s[i]>> \o SubSeq(rest, j, Len(rest))

\* The move and the save after it; `ok` is whether the disk took it.
Move(i, j, ok) ==
    /\ i \in 1..Len(strip) /\ j \in 1..Len(strip)
    /\ strip' = Moved(strip, i, j)
    /\ fresh' = FALSE
    /\ LET changed == strip' # strip
       IN IF changed
          THEN /\ seen' = strip'
               /\ names' = IF ok THEN strip' ELSE names
               /\ file' = IF ok THEN strip' ELSE file
               /\ left' = IF ok THEN strip' ELSE left
          ELSE UNCHANGED <<seen, names, file, left>>

Restart == strip' = <<>> /\ seen' = <<>> /\ names' = file /\ fresh' = FALSE /\ UNCHANGED <<file, left>>

Next == \/ \E l \in Lists : Roster(l)
        \/ \E i, j \in 1..Cardinality(Ais), ok \in BOOLEAN : Move(i, j, ok)
        \/ Restart
Spec == Init /\ [][Next]_vars

OneOfEach == Cardinality(Range(strip)) = Len(strip)
\* Only a move is ever written: no roster, however short, loses the place of an AI that is away.
KeepsTheMove == file = left /\ names = file
\* After a restart the first roster stands as the person left it.
FirstRoster == fresh => In(strip, file) = In(file, strip)
=============================================================================
