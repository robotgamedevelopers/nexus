---------------------------- MODULE AppPageTurns ----------------------------
(***************************************************************************)
(* The hand-over between the window's thread and a dashboard page's own    *)
(* (app/window/page_turns.h PageTurns). The window hands things over, some *)
(* of them navigations; the page's thread takes up all there is, runs its  *)
(* turn, in which a script of the page's may never end by itself, and      *)
(* finishes it. A script ends only when `stop` says so. The window may     *)
(* close at any time.                                                      *)
(*                                                                         *)
(* running: "no", "short" (a turn that ends by itself), "endless"          *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS Most, Bug

VARIABLES posted, taken, done, navigated, stop, ending, running, half
vars == <<posted, taken, done, navigated, stop, ending, running, half>>

Init == /\ posted = 0 /\ taken = 0 /\ done = 0 /\ navigated = 0
        /\ stop = FALSE /\ ending = FALSE /\ running = "no" /\ half = FALSE

\* As the code: one step under the lock. "early" is a flag set first, outside it, and the hand-over after.
Post(nav) ==
    /\ posted < Most /\ ~half
    /\ IF nav /\ Bug = "early"
       THEN stop' = TRUE /\ half' = TRUE /\ UNCHANGED <<posted, navigated>>
       ELSE /\ posted' = posted + 1 /\ half' = FALSE
            /\ navigated' = IF nav THEN posted + 1 ELSE navigated
            /\ stop' = IF nav /\ Bug # "nostop" THEN TRUE ELSE stop
    /\ UNCHANGED <<taken, done, ending, running>>
PostRest == /\ half /\ half' = FALSE /\ posted' = posted + 1 /\ navigated' = posted + 1
            /\ UNCHANGED <<taken, done, stop, ending, running>>

\* The thread also takes a turn of its own, for a timer of the page's, with nothing handed over.
Take(kind) == /\ running = "no"
              /\ taken' = posted /\ stop' = ending /\ running' = kind
              /\ UNCHANGED <<posted, done, navigated, ending, half>>
Finish == /\ running = "short" \/ (running = "endless" /\ stop)
          /\ running' = "no" /\ done' = taken
          /\ UNCHANGED <<posted, taken, navigated, stop, ending, half>>
End == /\ ~ending /\ ending' = TRUE /\ stop' = TRUE
       /\ UNCHANGED <<posted, taken, done, navigated, running, half>>

Next == \/ \E nav \in BOOLEAN : Post(nav)
        \/ PostRest
        \/ \E kind \in {"short", "endless"} : Take(kind)
        \/ Finish
        \/ End
Spec == Init /\ [][Next]_vars

InOrder == done <= taken /\ taken <= posted /\ navigated <= posted
\* No script keeps a navigation, or the window's close, waiting for ever.
NeverHeld == (running = "endless" /\ (navigated > taken \/ ending)) => stop
\* While the turn that navigates is not done, the page is not read as the one asked for.
Current == done >= navigated
OldNotCurrent == (running # "no" /\ navigated = taken /\ done < taken) => ~Current
=============================================================================
