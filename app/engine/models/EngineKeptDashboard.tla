------------------------ MODULE EngineKeptDashboard ------------------------
(***************************************************************************)
(* The dashboard that showed when the window closed shows again at the     *)
(* next launch (app/engine/tab_layout.h KeptDashboard and TabLayoutFile;   *)
(* v1.0.80's src/tab_order.h TabLayout, pending_). The server's tabs come  *)
(* and go; the person chooses one; an input has what shows written; the    *)
(* window ends and starts again, or is replaced live by a new one, which   *)
(* reads the file and is handed the strip.                                 *)
(*                                                                         *)
(* open   the tabs         shows  the one that shows, None for none        *)
(* pend   the kept one waited for        file  what the disk has           *)
(* want   ghost: the one the last launch ended on, until its tab came or   *)
(*        the person chose                                                 *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Boards, Ais, None, Bug

VARIABLES open, shows, pend, file, want
vars == <<open, shows, pend, file, want>>

Tabs == Boards \cup Ais
Board(t) == IF t \in Boards THEN t ELSE None

Init == open = {} /\ shows = None /\ pend = None /\ file = None /\ want = None

\* The server's tabs are `s` now, and `t` shows.
Server(s, t) ==
    /\ IF s = {} THEN t = None ELSE IF pend \in s THEN t = pend ELSE IF shows \in s THEN t = shows ELSE t \in s
    /\ open' = s /\ shows' = t
    /\ pend' = IF pend \in s \/ Bug = "early" THEN None ELSE pend
    /\ want' = IF want \in s THEN None ELSE want
    /\ UNCHANGED file
\* A choice is an input, and is written with it.
Choose(t) == /\ t \in open /\ t # shows
             /\ shows' = t /\ pend' = None /\ want' = None /\ file' = Board(t) /\ UNCHANGED open
Input == file' = (IF pend # None /\ Bug # "overwrite" THEN pend ELSE Board(shows)) /\ UNCHANGED <<open, shows, pend, want>>
Restart == open' = {} /\ shows' = None /\ pend' = file /\ want' = file /\ UNCHANGED file
Update == /\ pend' = IF file \in open \/ Bug = "update" THEN None ELSE file
          /\ want' = IF file \in open THEN None ELSE file
          /\ UNCHANGED <<open, shows, file>>

Next == \/ \E s \in SUBSET Tabs, t \in Tabs \cup {None} : Server(s, t)
        \/ \E t \in Tabs : Choose(t)
        \/ Input \/ Restart \/ Update
Spec == Init /\ [][Next]_vars

ShowsOne == IF open = {} THEN shows = None ELSE shows \in open
\* It is waited for and stays written, whatever else shows meanwhile, and shows as soon as it is there.
Waited == want # None => pend = want /\ file = want /\ want \notin open
=============================================================================
