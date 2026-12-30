--------------------------- MODULE EngineWindowHost ---------------------------
\* What the window host (app/engine/window_host.cpp refresh and paint) shows, and when it calls the game.
\*
\* The game is one of two scripts, or an edit that did not compile over the one still live. Script 2 fails while the
\* window is locked. A settings layer may be one nothing draws with ("bad"): the frame is then asked for once more, with
\* the last that drew. The state's tab is one the view draws ("a"), one the view fails on, or whose tree the engine
\* refuses ("bad"). A paint calls the game only when what it is called with changed; a failure leaves the last good
\* window, known for one that is old (`line`; the log says why, the person's window nothing); and a locked window never falls back to it, for it names a tab. The painter may fail
\* to draw a tree it took: an open card is then the hand-drawn window's, so that none has input unseen.
EXTENDS Naturals, Sequences

CONSTANT Bug    \* "none", or the fault a witness plants

VARIABLES locked, tab, live, broken,    \* the window, and the scripts
          setting,                      \* the settings layer
          edited,                       \* the scripts in force changed since the last call
          seen,                         \* what the game was last called with
          good,                         \* the last good window
          shown, drawable,              \* what the painter holds, and whether it is of the state as it is
          cards,                        \* an open card is the painter's to show and to answer, not the hand-drawn window's
          op, calls, changed, drawn     \* the last step: its name, the calls it made, whether they were due, and its result
vars == <<locked, tab, live, broken, setting, edited, seen, good, shown, drawable, cards, op, calls, changed, drawn>>

Nothing == [kind |-> "none", tab |-> "none", live |-> 0, line |-> FALSE]
View(t, s, l) == [kind |-> "view", tab |-> t, live |-> s, line |-> l]
TheLock == [kind |-> "lock", tab |-> "none", live |-> 0, line |-> FALSE]
Tabs == {"a", "bad"}
\* What the game is called with: a locked window's state does not say its tab.
Key == <<locked, IF locked THEN "hidden" ELSE tab, live, broken, setting>>
Due == Key # seen \/ edited
Never == <<FALSE, "none", 0, FALSE, "none">>

TypeOK ==
    /\ locked \in BOOLEAN /\ tab \in Tabs /\ live \in 1..2 /\ broken \in BOOLEAN
    /\ shown.kind \in {"none", "view", "lock"} /\ good.kind \in {"none", "view"}
    /\ edited \in BOOLEAN /\ drawable \in BOOLEAN /\ calls \in 0..2 /\ setting \in {"good", "bad"} /\ drawn \in BOOLEAN /\ cards \in BOOLEAN

Init ==
    /\ locked = FALSE /\ tab = "a" /\ live = 1 /\ broken = FALSE /\ edited = FALSE /\ setting = "good"
    /\ seen = Never /\ good = Nothing /\ shown = Nothing /\ drawable = FALSE
    /\ op = "init" /\ calls = 0 /\ changed = FALSE /\ drawn = FALSE /\ cards = FALSE

Step(name) == op' = name /\ calls' = 0 /\ changed' = FALSE /\ drawn' = FALSE /\ UNCHANGED cards
Kept == UNCHANGED <<seen, good, shown, drawable>>

SetLock(l) == locked' = l /\ Step(IF l THEN "lock" ELSE "unlock") /\ Kept /\ UNCHANGED <<tab, live, broken, setting, edited>>
SetTab(t) == tab' = t /\ Step("tab_" \o t) /\ Kept /\ UNCHANGED <<locked, live, broken, setting, edited>>
Edit(s) == live' = s /\ broken' = FALSE /\ edited' = TRUE /\ Step(IF s = 1 THEN "edit_1" ELSE "edit_2") /\ Kept /\ UNCHANGED <<locked, tab, setting>>
BreakScript == broken' = TRUE /\ Step("break") /\ Kept /\ UNCHANGED <<locked, tab, live, setting, edited>>
SetSetting(s) == setting' = s /\ Step("setting_" \o s) /\ Kept /\ UNCHANGED <<locked, tab, live, broken, edited>>

\* The last good window, known for old, or nothing where there is none. A locked window keeps none of it.
Fallback ==
    IF locked /\ Bug # "locked_fallback"
    THEN shown' = Nothing /\ drawable' = FALSE
    ELSE IF good.kind = "none"
    THEN shown' = shown /\ drawable' = FALSE
    ELSE shown' = View(good.tab, good.live, Bug # "silent") /\ drawable' = TRUE

Refresh ==
    IF ~Due /\ Bug # "always_calls"
    THEN Kept /\ calls' = 0
    ELSE /\ seen' = Key
         /\ calls' = (IF setting = "bad" THEN 2 ELSE 1)
         /\ IF locked /\ live = 1
            THEN shown' = TheLock /\ drawable' = TRUE /\ good' = good
            ELSE IF ~locked /\ tab = "a"
            THEN shown' = View(tab, live, broken) /\ good' = View(tab, live, FALSE) /\ drawable' = TRUE
            ELSE Fallback /\ good' = good

\* `ok`: the painter draws the tree it holds.
Paint(ok) ==
    /\ Refresh
    /\ op' = (IF ok THEN "paint" ELSE "paint_fails")
    /\ changed' = Due
    /\ edited' = FALSE
    /\ drawn' = (drawable' /\ ok)
    /\ cards' = (IF Bug = "unseen_card" THEN drawable' ELSE drawn')
    /\ UNCHANGED <<locked, tab, live, broken, setting>>

Next ==
    \/ \E l \in BOOLEAN : SetLock(l)
    \/ \E t \in Tabs : SetTab(t)
    \/ \E s \in 1..2 : Edit(s)
    \/ BreakScript
    \/ \E s \in {"good", "bad"} : SetSetting(s)
    \/ \E ok \in BOOLEAN : Paint(ok)

Spec == Init /\ [][Next]_vars

\* A still window calls nothing.
StillIsFree == calls > 0 => changed
\* Once a good window was drawn, an unlocked one always is.
KeepsTheWindow == (op = "paint" /\ ~locked /\ good.kind = "view") => drawn
\* What a locked window draws is the lock.
LockedNamesNothing == (op = "paint" /\ locked) => shown.kind = (IF drawn THEN "lock" ELSE "none")
\* What an unlocked window draws is the state as it is, or is known not to be.
SaysWhenItIsOld ==
    (op = "paint" /\ ~locked /\ drawn) => (shown.line \/ (shown.tab = tab /\ shown.live = live /\ ~broken))
\* A card is the painter's only where its last frame was drawn.
NoUnseenCard == op \in {"paint", "paint_fails"} => cards = drawn
=============================================================================
