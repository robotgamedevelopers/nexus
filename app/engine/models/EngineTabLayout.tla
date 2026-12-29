-------------------------- MODULE EngineTabLayout --------------------------
(***************************************************************************)
(* Where the person put the window's tabs, once one was moved into another *)
(* group (app/engine/tab_layout.h arrange_tabs and TabLayoutFile; v1.0.80's *)
(* src/tab_order.h TabLayout). Tabs come and go; the person arranges the   *)
(* open ones; the disk takes a write or refuses it; the window ends and    *)
(* starts again. A tab an AI opened (Passing) is of one launch alone.      *)
(*                                                                         *)
(* open    the open tabs            places  [tab, group] in order, "" for   *)
(*                                          a tab in its kind's own group  *)
(* saved   the last write tried     file    what the disk has              *)
(* left    ghost: the places as the person last left them, in this launch  *)
(*         or, after a restart, as the last write that was taken has them  *)
(* kept    ghost: that write                                               *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Lasting, Passing, Groups, Bug

VARIABLES open, places, saved, file, left, kept
vars == <<open, places, saved, file, left, kept>>

Tabs == Lasting \cup Passing
Range(s) == {s[i] : i \in DOMAIN s}
TabsOf(rows) == {r[1] : r \in Range(rows)}
Rows(s) == {rows \in [1..Cardinality(s) -> s \X Groups] : TabsOf(rows) = s}
Written(rows) == IF Bug = "passing" THEN rows ELSE SelectSeq(rows, LAMBDA r : r[1] \in Lasting)

Init == open = {} /\ places = <<>> /\ saved = <<>> /\ file = <<>> /\ left = <<>> /\ kept = <<>>

Open(t) == t \notin open /\ open' = open \cup {t} /\ UNCHANGED <<places, saved, file, left, kept>>
Close(t) == /\ t \in open /\ open' = open \ {t}
            /\ places' = IF Bug = "closeforgets" THEN SelectSeq(places, LAMBDA r : r[1] # t) ELSE places
            /\ UNCHANGED <<saved, file, left, kept>>
\* The arrangement and the save after it. One that is not every open tab once is refused.
Arrange(rows, ok) ==
    /\ UNCHANGED open
    /\ IF Len(rows) # Cardinality(open) \/ TabsOf(rows) # open
       THEN UNCHANGED <<places, saved, file, left, kept>>
       ELSE /\ places' = rows /\ left' = rows
            /\ IF Written(rows) = saved THEN UNCHANGED <<saved, file, kept>>
               ELSE /\ saved' = Written(rows)
                    /\ file' = IF ok THEN Written(rows) ELSE file
                    /\ kept' = IF ok THEN Written(rows) ELSE kept
Restart == open' = {} /\ places' = file /\ saved' = file /\ left' = kept /\ UNCHANGED <<file, kept>>

Next == \/ \E t \in Tabs : Open(t) \/ Close(t)
        \/ \E s \in SUBSET Tabs : \E rows \in Rows(s), ok \in BOOLEAN : Arrange(rows, ok)
        \/ Restart
Spec == Init /\ [][Next]_vars

OneOfEach == Cardinality(TabsOf(places)) = Len(places)
\* Only the person moves a tab: one that went has its place again when it comes back, after a restart too.
PlacesStand == places = left
OfThisLaunch == \A r \in Range(file) : r[1] \in Lasting
=============================================================================
