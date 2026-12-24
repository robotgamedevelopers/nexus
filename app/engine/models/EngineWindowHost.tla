--------------------------- MODULE EngineWindowHost ---------------------------
\* What the window host (app/engine/window_host.cpp refresh and paint) shows, and when it calls the game.
\*
\* The game is one of two scripts, or an edit that did not compile over the one still live. Script 2 fails while the
\* window is locked. A settings layer may be one nothing draws with ("bad"): the frame is then asked for once more, with
\* the last that drew. Or the call is ended for time ("late"): the last good window stays, without a line, and the next
\* paint asks again; the third in a row is a failure like any other. The state's tab is one the view draws ("a"), one the view fails on, or whose tree the engine
\* refuses ("bad"). A paint calls the game only when what it is called with changed; a failure leaves the last good
\* window with a line that says so; and a locked window never falls back to it, for it names a tab.
EXTENDS Naturals, Sequences

CONSTANT Bug    \* "none", or the fault a witness plants

VARIABLES locked, tab, live, broken,    \* the window, and the scripts
          setting,                      \* the settings layer
          lates,                        \* calls ended for time, in a row
          edited,                       \* the scripts in force changed since the last call
          seen,                         \* what the game was last called with
          good,                         \* the last good window
          shown, drawable,              \* what the painter holds, and whether it is of the state as it is
          op, calls, changed, drawn     \* the last step: its name, the calls it made, whether they were due, and its result
vars == <<locked, tab, live, broken, setting, lates, edited, seen, good, shown, drawable, op, calls, changed, drawn>>

Nothing == [kind |-> "none", tab |-> "none", live |-> 0, line |-> FALSE]
View(t, s, l) == [kind |-> "view", tab |-> t, live |-> s, line |-> l]
TheLock == [kind |-> "lock", tab |-> "none", live |-> 0, line |-> FALSE]
Tabs == {"a", "bad"}
\* What the game is called with: a locked window's state does not say its tab.
Key == <<locked, IF locked THEN "hidden" ELSE tab, live, broken, setting>>
AskAgain == lates \in 1..2
Due == Key # seen \/ edited \/ AskAgain
Never == <<FALSE, "none", 0, FALSE, "none">>

TypeOK ==
    /\ locked \in BOOLEAN /\ tab \in Tabs /\ live \in 1..2 /\ broken \in BOOLEAN
    /\ shown.kind \in {"none", "view", "lock"} /\ good.kind \in {"none", "view"}
    /\ edited \in BOOLEAN /\ drawable \in BOOLEAN /\ calls \in 0..2 /\ setting \in {"good", "bad", "late"} /\ lates \in 0..3 /\ drawn \in BOOLEAN

Init ==
    /\ locked = FALSE /\ tab = "a" /\ live = 1 /\ broken = FALSE /\ edited = FALSE /\ setting = "good" /\ lates = 0
    /\ seen = Never /\ good = Nothing /\ shown = Nothing /\ drawable = FALSE
    /\ op = "init" /\ calls = 0 /\ changed = FALSE /\ drawn = FALSE

Step(name) == op' = name /\ calls' = 0 /\ changed' = FALSE /\ drawn' = FALSE
Kept == UNCHANGED <<seen, good, shown, drawable>>

SetLock(l) == locked' = l /\ Step(IF l THEN "lock" ELSE "unlock") /\ Kept /\ UNCHANGED <<tab, live, broken, setting, lates, edited>>
SetTab(t) == tab' = t /\ Step("tab_" \o t) /\ Kept /\ UNCHANGED <<locked, live, broken, setting, lates, edited>>
Edit(s) == live' = s /\ broken' = FALSE /\ edited' = TRUE /\ Step(IF s = 1 THEN "edit_1" ELSE "edit_2") /\ Kept /\ UNCHANGED <<locked, tab, setting, lates>>
BreakScript == broken' = TRUE /\ Step("break") /\ Kept /\ UNCHANGED <<locked, tab, live, setting, lates, edited>>
SetSetting(s) == setting' = s /\ Step("setting_" \o s) /\ Kept /\ UNCHANGED <<locked, tab, live, broken, lates, edited>>

\* The last good window, with the line, or nothing where there is none. A locked window keeps none of it.
Fallback ==
    IF locked /\ Bug # "locked_fallback"
    THEN shown' = Nothing /\ drawable' = FALSE
    ELSE IF good.kind = "none"
    THEN shown' = shown /\ drawable' = FALSE
    ELSE shown' = View(good.tab, good.live, Bug # "silent") /\ drawable' = TRUE

Refresh ==
    IF ~Due /\ Bug # "always_calls"
    THEN Kept /\ calls' = 0 /\ UNCHANGED lates
    ELSE /\ seen' = Key
         /\ calls' = (IF setting = "bad" THEN 2 ELSE 1)
         /\ lates' = (IF setting # "late" THEN 0 ELSE IF lates = 3 THEN 3 ELSE lates + 1)
         /\ IF setting = "late" /\ (lates < 2 \/ Bug = "asks_for_ever") /\ ~locked /\ good.kind = "view"
            THEN shown' = View(good.tab, good.live, FALSE) /\ drawable' = TRUE /\ good' = good
            ELSE IF setting = "late"
            THEN Fallback /\ good' = good
            ELSE IF locked /\ live = 1
            THEN shown' = TheLock /\ drawable' = TRUE /\ good' = good
            ELSE IF ~locked /\ tab = "a"
            THEN shown' = View(tab, live, broken) /\ good' = View(tab, live, FALSE) /\ drawable' = TRUE
            ELSE Fallback /\ good' = good

Paint ==
    /\ Refresh
    /\ op' = "paint"
    /\ changed' = Due
    /\ edited' = FALSE
    /\ drawn' = drawable'
    /\ UNCHANGED <<locked, tab, live, broken, setting>>

Next ==
    \/ \E l \in BOOLEAN : SetLock(l)
    \/ \E t \in Tabs : SetTab(t)
    \/ \E s \in 1..2 : Edit(s)
    \/ BreakScript
    \/ \E s \in {"good", "bad", "late"} : SetSetting(s)
    \/ Paint

Spec == Init /\ [][Next]_vars

\* A still window calls nothing.
StillIsFree == calls > 0 => changed
\* Once a good window was drawn, an unlocked one always is.
KeepsTheWindow == (op = "paint" /\ ~locked /\ good.kind = "view") => drawn
\* What a locked window draws is the lock.
LockedNamesNothing == (op = "paint" /\ locked) => shown.kind = (IF drawn THEN "lock" ELSE "none")
\* What an unlocked window draws is the state as it is, or says that it is not.
SaysWhenItIsOld ==
    (op = "paint" /\ ~locked /\ drawn) => (shown.line \/ AskAgain \/ (shown.tab = tab /\ shown.live = live /\ ~broken))
=============================================================================
