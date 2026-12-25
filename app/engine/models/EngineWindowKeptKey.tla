-------------------------- MODULE EngineWindowKeptKey --------------------------
\* The key that pressed a button in the window (app/engine/kept_key.h): what it types and its repeats go nowhere, whatever
\* has the keyboard by then, and nothing else is lost: not another key's text, nor a paste or a composition, which come
\* as text with no key before them.
EXTENDS Naturals, TLC

CONSTANT Bug

VARIABLES key, held, types,    \* the code's
          pressing,            \* the key that pressed a button and is down still, or "none"
          typing,              \* the key whose text may come next, or "none"
          its,                 \* whether the last step was that key's own repeat, or its text
          op, what, repeat, dropped   \* the last step: its key or text, whether the key was a repeat, and the code's answer
vars == <<key, held, types, pressing, typing, its, op, what, repeat, dropped>>

Keys == {"space", "enter", "letter"}
Texts == {"space", "letter", "paste", "composing"}

TypeOK == key \in Keys \cup {"none"} /\ held \in BOOLEAN /\ types \in BOOLEAN /\ pressing \in Keys \cup {"none"}
          /\ typing \in Keys \cup {"none"} /\ its \in BOOLEAN /\ dropped \in BOOLEAN /\ repeat \in BOOLEAN

Init == key = "none" /\ held = FALSE /\ types = FALSE /\ pressing = "none" /\ typing = "none"
        /\ its = FALSE /\ op = "init" /\ what = "none" /\ repeat = FALSE /\ dropped = FALSE

\* `button`: a button has the keyboard and takes the key, Space and Enter alone (the host asks for the repeat first).
Down(k, rep, button) ==
    LET again == rep /\ held /\ k = key /\ Bug # "repeats_go_on"
        presses == button /\ ~again /\ k \in {"space", "enter"} IN
    /\ op' = "down" /\ what' = k /\ repeat' = rep /\ dropped' = again
    /\ held' = (again \/ presses)
    /\ key' = (IF presses THEN k ELSE key)
    /\ types' = ((again \/ presses) /\ k = "space")
    /\ pressing' = (IF presses THEN k ELSE IF rep /\ k = pressing THEN pressing ELSE "none")
    /\ typing' = k /\ its' = (rep /\ pressing # "none" /\ k = pressing)

Text(t) ==
    /\ op' = "text" /\ what' = t /\ repeat' = FALSE
    /\ dropped' = (types /\ (t = "space" \/ Bug = "any_text"))
    /\ types' = FALSE /\ typing' = "none"
    /\ its' = (t = "space" /\ pressing = "space" /\ typing = "space")
    /\ UNCHANGED <<key, held, pressing>>

Up(k) ==
    /\ op' = "up" /\ what' = k /\ repeat' = FALSE /\ dropped' = FALSE
    /\ held' = (held /\ k # key) /\ types' = (types /\ k # key)
    /\ pressing' = (IF k = pressing THEN "none" ELSE pressing) /\ typing' = (IF k = typing THEN "none" ELSE typing)
    /\ its' = FALSE /\ UNCHANGED key

Blur ==
    /\ op' = "blur" /\ what' = "none" /\ repeat' = FALSE /\ dropped' = FALSE
    /\ held' = FALSE /\ types' = FALSE /\ pressing' = "none" /\ typing' = "none" /\ its' = FALSE /\ UNCHANGED key

Next ==
    \/ \E k \in Keys, r \in BOOLEAN, b \in BOOLEAN : Down(k, r, b)
    \/ \E t \in Texts : Text(t)
    \/ \E k \in Keys : Up(k)
    \/ Blur
Spec == Init /\ [][Next]_vars

\* What a button's key types and its repeats go nowhere, wherever the keyboard is by then; and nothing else is lost.
ButtonTypesNothing == its => dropped
NothingElseIsLost == dropped => its
=============================================================================
