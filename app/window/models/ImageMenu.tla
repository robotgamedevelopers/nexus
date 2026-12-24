----------------------------- MODULE ImageMenu -----------------------------
\* The image menu (app/window/image_menu.h ImageMenuGesture; issue #1098): the window's one context menu. A right press on a
\* reply's image opens it at the pointer with one row, Copy Image. The press that opened it is held: a lift on the
\* row after it moved (a press and slide) copies; a lift that never moved is a click, and the menu stays open. While it
\* is open a primary press on the row is held for its lift (on the row it copies, off it closes); any other press closes
\* it and is the menu's alone, so no selection starts under it; a right press on an image opens it again there. The
\* arrows light the row, Enter copies the lit row (or closes with none lit), Escape closes, any other key is taken and
\* does nothing; a cancel (the system took the press, a scroll, the tab went) closes it. Nothing else copies.
\*
\* Fault names a broken gesture, for the reversed witnesses: "open-copies" copies on the press that opens the menu;
\* "off-press-passes" hands a press off the menu, while it shows, on to the transcript.
EXTENDS Naturals

CONSTANTS Fault

Phases == {"closed", "held", "open"}
Acts == {"none", "down", "move", "up", "key", "cancel"}
Keys == {"up", "down", "enter", "escape", "other"}

VARIABLES phase, fresh, moved, lit, keyed, last
vars == <<phase, fresh, moved, lit, keyed, last>>

\* last: the step just taken: its act, whether the menu showed before it, whether it copied, whether the event went
\* on past the menu (to the transcript), and for a key which key.
Last == [act : Acts, shown : BOOLEAN, copied : BOOLEAN, passed : BOOLEAN, key : Keys \cup {"none"},
         clickUp : BOOLEAN]

TypeOK == /\ phase \in Phases
          /\ fresh \in BOOLEAN /\ moved \in BOOLEAN /\ lit \in BOOLEAN /\ keyed \in BOOLEAN
          /\ last \in Last

Closed == /\ phase' = "closed" /\ fresh' = FALSE /\ moved' = FALSE /\ lit' = FALSE /\ keyed' = FALSE

Init == /\ phase = "closed" /\ fresh = FALSE /\ moved = FALSE /\ lit = FALSE /\ keyed = FALSE
        /\ last = [act |-> "none", shown |-> FALSE, copied |-> FALSE, passed |-> FALSE, key |-> "none",
                   clickUp |-> FALSE]

Did(act, copied, passed, key, clickUp) ==
    last' = [act |-> act, shown |-> phase # "closed", copied |-> copied, passed |-> passed, key |-> key,
             clickUp |-> clickUp]

\* A press: `secondary` the right button, `onImage` on a reply's image, `onRow` on the menu's row.
Down(secondary, onImage, onRow) ==
    IF secondary /\ onImage
    THEN /\ phase' = "held" /\ fresh' = TRUE /\ moved' = FALSE /\ lit' = FALSE /\ keyed' = keyed
         /\ Did("down", Fault = "open-copies", FALSE, "none", FALSE)
    ELSE IF phase = "closed"
    THEN /\ UNCHANGED <<phase, fresh, moved, lit, keyed>>
         /\ Did("down", FALSE, TRUE, "none", FALSE)
    ELSE IF onRow /\ ~secondary
    THEN /\ phase' = "held" /\ fresh' = FALSE /\ lit' = TRUE /\ UNCHANGED <<moved, keyed>>
         /\ Did("down", FALSE, FALSE, "none", FALSE)
    ELSE /\ Closed
         /\ Did("down", FALSE, Fault = "off-press-passes", "none", FALSE)

\* The pointer moved: `far` past a click's stillness from the opening press; `onRow` over the row.
Move(far, onRow) ==
    /\ phase # "closed"
    /\ moved' = (moved \/ (phase = "held" /\ fresh /\ far))
    /\ lit' = IF onRow \/ phase = "held" \/ ~keyed THEN onRow ELSE lit
    /\ UNCHANGED <<phase, fresh, keyed>>
    /\ Did("move", FALSE, FALSE, "none", FALSE)

\* The press lifted, on the row or off it.
Up(onRow) ==
    /\ phase = "held"
    /\ IF onRow /\ (~fresh \/ moved)
       THEN Closed /\ Did("up", TRUE, FALSE, "none", FALSE)
       ELSE IF ~fresh
       THEN Closed /\ Did("up", FALSE, FALSE, "none", FALSE)
       ELSE /\ phase' = "open" /\ lit' = FALSE /\ UNCHANGED <<fresh, moved, keyed>>
            /\ Did("up", FALSE, FALSE, "none", ~moved)

Key(k) ==
    /\ phase = "open"
    /\ CASE k \in {"up", "down"} ->
              /\ lit' = TRUE /\ keyed' = TRUE /\ UNCHANGED <<phase, fresh, moved>>
              /\ Did("key", FALSE, FALSE, k, FALSE)
         [] k = "enter" -> Closed /\ Did("key", lit, FALSE, k, FALSE)
         [] k = "escape" -> Closed /\ Did("key", FALSE, FALSE, k, FALSE)
         [] k = "other" -> UNCHANGED <<phase, fresh, moved, lit, keyed>> /\ Did("key", FALSE, FALSE, k, FALSE)

Cancel == /\ phase # "closed" /\ Closed /\ Did("cancel", FALSE, FALSE, "none", FALSE)

Next == \/ \E s, i, r \in BOOLEAN : Down(s, i, r)
        \/ \E f, r \in BOOLEAN : Move(f, r)
        \/ \E r \in BOOLEAN : Up(r)
        \/ \E k \in Keys : Key(k)
        \/ Cancel

Spec == Init /\ [][Next]_vars

\* Only a pick copies: a lift on the row (not the opening press's still click) or Enter with the row lit.
CopyOnlyByPick == last.copied => last.act \in {"up", "key"} /\ (last.act = "key" => last.key = "enter")
\* The press that opens the menu copies nothing.
OpenCopiesNothing == last.act = "down" => ~last.copied
\* A press while the menu shows is the menu's: nothing under it sees it (no selection starts behind a menu).
PressWhileShownIsTaken == last.act = "down" /\ last.shown => ~last.passed
\* Escape closes it with nothing done; a click (the opening press lifted where it went down) leaves it open.
EscapeCloses == last.act = "key" /\ last.key = "escape" => phase = "closed" /\ ~last.copied
ClickLeavesItOpen == last.clickUp => phase = "open" /\ ~last.copied
\* While it is open no key reaches anything else (modal), and an other key does nothing.
OtherKeyDoesNothing == last.act = "key" /\ last.key = "other" => phase = "open" /\ ~last.copied
\* Nothing is lit while it is closed.
LitOnlyWhileShown == phase = "closed" => ~lit

\* Non-vacuity: a copy is reachable (its witness, WImageMenuCopies.cfg, finds it as a violation of NoCopy).
NoCopy == ~last.copied
=============================================================================
