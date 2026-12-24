--------------------------- MODULE EngineWindowPress ---------------------------
\* Who has a held press in the window (app/engine/press_owner.h), while part of it, the page, is drawn by hand: a press
\* that began on the page is the hand-drawn window's to its end, wherever it goes, and one that began on the window's own
\* is the window's. Escape and a lost focus cancel a press of the window's and leave the page's alone
\* (app/engine/window_host.cpp); only what opens over the window makes both forgotten.
EXTENDS Naturals, TLC

CONSTANT Bug

VARIABLES owner, hover,     \* the code's
          began, whole,     \* the held press: where it began ("none" for none held), and that nothing cancelled it
          op, to, leave     \* the last step, where it sent the input, and whether the hover ended
vars == <<owner, hover, began, whole, op, to, leave>>

Owners == {"none", "page", "element", "kit"}
Place(taken, page) == IF taken THEN "element" ELSE IF page THEN "page" ELSE "kit"
Side(o) == IF o = "page" THEN "page" ELSE "window"

TypeOK == owner \in Owners /\ hover \in BOOLEAN /\ began \in {"none", "page", "window"} /\ whole \in BOOLEAN
          /\ to \in Owners /\ leave \in BOOLEAN

Init == owner = "none" /\ hover = FALSE /\ began = "none" /\ whole = FALSE /\ op = "init" /\ to = "none" /\ leave = FALSE

Down(taken, page) ==
    LET o == Place(taken, page) IN
    /\ owner' = o /\ to' = o
    /\ leave' = (o = "page" /\ hover) /\ hover' = (hover /\ o # "page")
    /\ began' = Side(o) /\ whole' = TRUE /\ op' = "down"

Move(taken, page) ==
    LET o == Place(taken, page) IN
    /\ op' = "move" /\ UNCHANGED <<owner, began, whole>>
    /\ IF owner # "none" /\ ~(Bug = "page_drag_to_kit" /\ owner = "page" /\ o = "kit")
       THEN to' = owner /\ leave' = FALSE /\ UNCHANGED hover
       ELSE /\ to' = o
            /\ leave' = (o = "page" /\ hover)
            /\ hover' = (IF o = "kit" THEN TRUE ELSE IF o = "page" THEN FALSE ELSE hover)

Up(taken, page) ==
    /\ to' = (IF owner # "none" THEN owner ELSE Place(taken, page))
    /\ owner' = "none" /\ leave' = FALSE /\ began' = "none" /\ whole' = FALSE /\ op' = "up" /\ UNCHANGED hover

Mine == owner \in {"element", "kit"}

\* The window lost the focus, or something opened over it ("covered"): a page's press goes on, unless covered.
Cancel(covered) ==
    LET gone == Mine \/ covered \/ (Bug = "cancel_forgets" /\ owner = "page") IN
    /\ to' = (IF gone THEN owner ELSE "none") /\ owner' = (IF gone THEN "none" ELSE owner)
    /\ leave' = hover /\ hover' = FALSE
    /\ whole' = (whole /\ ~Mine /\ ~covered)
    /\ op' = (IF covered THEN "covered" ELSE "cancel") /\ UNCHANGED began

Escape ==
    IF Mine
    THEN /\ to' = owner /\ owner' = "none" /\ leave' = hover /\ hover' = FALSE /\ op' = "escape"
         /\ whole' = FALSE /\ UNCHANGED began
    ELSE to' = "none" /\ leave' = FALSE /\ op' = "escape" /\ UNCHANGED <<owner, hover, began, whole>>

\* The element that holds the press gives it to the kit (a tab's menu, once the press moves sideways: elements/drop_menu.cpp).
Give ==
    /\ owner' = (IF owner = "element" \/ (Bug = "give_takes_page" /\ owner = "page") THEN "kit" ELSE owner)
    /\ to' = "none" /\ leave' = FALSE /\ op' = "give" /\ UNCHANGED <<hover, began, whole>>

Next ==
    \/ \E t \in BOOLEAN, p \in BOOLEAN : Down(t, p) \/ Move(t, p) \/ Up(t, p)
    \/ \E c \in BOOLEAN : Cancel(c)
    \/ Escape
    \/ Give
Spec == Init /\ [][Next]_vars

\* A press nothing cancelled is held by the side it began on, and its moves and release go there.
HeldWhereItBegan == whole => (owner # "none" /\ Side(owner) = began)
PressStaysWhole == [][(whole /\ op' \in {"move", "up"}) => Side(to') = began]_vars
\* Nothing hovers over the window while the page holds the press.
NoHoverUnderAPageDrag == owner = "page" => ~hover
\* Once cancelled, nothing of the window's is held or hovered; once covered, nothing at all is held.
CancelledLetsGo == (op \in {"cancel", "covered"} => (~Mine /\ ~hover)) /\ (op = "covered" => owner = "none")
=============================================================================
