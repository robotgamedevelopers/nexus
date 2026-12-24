--------------------------- MODULE EngineWindowLink ---------------------------
(***************************************************************************)
(* One window after another on the server's one connection: WindowLink     *)
(* (app/engine/window_link.h).                                             *)
(*                                                                         *)
(*   window    the number of the window there is                          *)
(*   serves    the number of the window the server believes it speaks with *)
(*   to        what is on its way to the server: "gone", in order          *)
(*   from      what is on its way from it, in order: "w", a word for the   *)
(*             window it serves as it says it, or "open", its answer       *)
(*   owed      the answers the server still owes                          *)
(*   passed    history: the last word passed on, and to which window       *)
(***************************************************************************)
EXTENDS Integers, Sequences

CONSTANTS Bug, Windows, Room
VARIABLES window, serves, to, from, owed, passed
vars == <<window, serves, to, from, owed, passed>>

Init == window = 1 /\ serves = 1 /\ to = <<>> /\ from = <<>> /\ owed = 0 /\ passed = <<1, 1>>

\* The window is gone and another follows: the server is told.
Follow ==
    /\ window < Windows
    /\ window' = window + 1 /\ to' = Append(to, "gone")
    /\ owed' = (IF Bug = "flag" THEN 1 ELSE owed + 1)
    /\ UNCHANGED <<serves, from, passed>>
\* The server reads it, and answers.
Reads == to # <<>> /\ Len(from) < Room /\ to' = Tail(to) /\ serves' = serves + 1 /\ from' = Append(from, "open")
         /\ UNCHANGED <<window, owed, passed>>
Says == Len(from) < Room /\ from' = Append(from, "w") /\ UNCHANGED <<window, serves, to, owed, passed>>

\* A word's window is told by the answers still behind it and the ones not read yet.
Opens(q) == Len(SelectSeq(q, LAMBDA m : m = "open"))
MeantFor == serves - Opens(from)
Hears ==
    /\ from # <<>> /\ from' = Tail(from)
    /\ IF Head(from) = "open" THEN owed' = (IF owed = 0 THEN 0 ELSE owed - 1) /\ UNCHANGED passed
       ELSE /\ passed' = (IF owed = 0 THEN <<MeantFor, window>> ELSE passed)
            /\ UNCHANGED owed
    /\ UNCHANGED <<window, serves, to>>

Next == Follow \/ Reads \/ Says \/ Hears
Spec == Init /\ [][Next]_vars

\* What a window hears was said to it.
OnlyItsOwn == passed[1] = passed[2]
\* And once the server has caught up, it hears again.
CaughtUp == (to = <<>> /\ Opens(from) = 0) => owed = 0
=============================================================================
