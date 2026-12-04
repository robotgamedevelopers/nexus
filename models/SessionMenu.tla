----------------------------- MODULE SessionMenu -----------------------------
(***************************************************************************)
(* The session menu's one gesture (src/account_menu.h SessionMenuGesture,  *)
(* docs/accounts.md "Sessions"). One click on the selected AI's tab opens  *)
(* the menu of that AI's live sessions under the tab ("held" while the     *)
(* press is down); lifted without going down onto the menu, it stays       *)
(* "open". Open: a press on a row is held and its lift on a row picks it;  *)
(* any other press closes it; Up and Down light the next row, stopping at  *)
(* the ends; Enter picks the lit row; Escape closes. Held: a lift on a row *)
(* picks it, a lift elsewhere after the press went down closes it, and a   *)
(* move mostly sideways past the threshold before it went down closes the  *)
(* menu and becomes the tab's move. A press anywhere else never opens it.  *)
(*                                                                         *)
(* The pointer is abstracted to where it is (the selected tab, another     *)
(* tab, a row, anywhere else) and how far a move is from the press: still  *)
(* (within the threshold), down or sideways (past it, mostly that way).    *)
(* Order is the rows top to bottom, for the arrows' arithmetic. phase is   *)
(* the gesture's; hovered the row lit; chosen the row picked (None after   *)
(* any other event); moving that the press became the tab's move; decided *)
(* that the press went down onto the menu; last the event, where, the      *)
(* phase it found, decided then and the row lit then.                      *)
(*                                                                         *)
(* SessionMenuTrace.tla checks a random walk of the code against it        *)
(* (tests/model/session_menu_walk.cpp); witnesses/WSessionMenu*.tla are    *)
(* the reversed witnesses.                                                 *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Order, None

\* The rows the configurations check, top to bottom (a .cfg cannot write a sequence: Order <- ThreeRows).
ThreeRows == <<"r1", "r2", "r3">>

Rows == {Order[i] : i \in 1..Len(Order)}
Idx(r) == CHOOSE i \in 1..Len(Order) : Order[i] = r
Places == {"active", "other", "off"} \cup Rows
Ways == {"still", "down", "sideways"}
Keys == {"up", "down", "enter", "esc"}
Phases == {"closed", "held", "open", "tabmove"}
Shows == {"held", "open"}
Min(a, b) == IF a < b THEN a ELSE b
Max(a, b) == IF a > b THEN a ELSE b

VARIABLES phase, hovered, chosen, moving, decided, last

vars == <<phase, hovered, chosen, moving, decided, last>>

Init ==
    /\ phase = "closed"
    /\ hovered = None
    /\ chosen = None
    /\ moving = FALSE
    /\ decided = FALSE
    /\ last = [op |-> "init", at |-> "off", from |-> "closed", decided |-> FALSE, lit |-> None]

Did(op, at) == last' = [op |-> op, at |-> at, from |-> phase, decided |-> decided, lit |-> hovered]

Close == phase' = "closed" /\ hovered' = None /\ decided' = FALSE

\* A press. Open: on a row it is held for its lift, decided (it never moves the tab); anywhere else it closes the menu.
\* Held (a second finger): closes. Otherwise only a click on the selected AI's tab opens the menu.
PressAt(at) ==
    /\ chosen' = None
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN IF at \in Rows
                THEN phase' = "held" /\ hovered' = at /\ decided' = TRUE
                ELSE Close
         ELSE IF phase = "held"
           THEN Close
           ELSE /\ phase' = IF at = "active" THEN "held" ELSE "closed"
                /\ hovered' = None
                /\ decided' = FALSE
    /\ Did("press", at)

\* The pointer moves. Open: the row under it is lit. Held and undecided, sideways past the threshold: the menu closes and
\* the tab moves. Held otherwise: the row under it is lit, and a move down past the threshold decides the press.
MoveTo(at, way) ==
    /\ chosen' = None
    /\ CASE phase = "open" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving, decided>>
         [] phase = "held" /\ way = "sideways" /\ ~decided ->
              /\ phase' = "tabmove" /\ hovered' = None /\ moving' = TRUE /\ UNCHANGED decided
         [] phase = "held" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE None) /\ UNCHANGED <<phase, moving>>
              /\ decided' = (decided \/ way = "down")
         [] OTHER -> UNCHANGED <<phase, hovered, moving, decided>>
    /\ Did(IF way = "sideways" THEN "side" ELSE "move", at)

\* The finger lifts. Held: on a row it picks it and closes; off the rows a click left undecided stays open, a decided
\* press closes. The tab's move ends. Open or closed: nothing.
LiftAt(at) ==
    /\ moving' = FALSE
    /\ CASE phase = "held" /\ at \in Rows -> chosen' = at /\ Close
         [] phase = "held" /\ decided -> chosen' = None /\ Close
         [] phase = "held" -> chosen' = None /\ phase' = "open" /\ hovered' = None /\ UNCHANGED decided
         [] phase = "tabmove" -> chosen' = None /\ phase' = "closed" /\ UNCHANGED <<hovered, decided>>
         [] OTHER -> chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did("lift", at)

\* The row the arrow lights: the top one when none is lit; one step up or down, stopping at the ends.
Step(k) == IF hovered = None THEN Order[1]
           ELSE IF k = "down" THEN Order[Min(Idx(hovered) + 1, Len(Order))]
           ELSE Order[Max(Idx(hovered) - 1, 1)]

\* A key, which only an open menu takes.
KeyPress(k) ==
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = Step(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k = "enter" -> chosen' = hovered /\ Close
                [] OTHER -> chosen' = None /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

\* The system takes the pointer: a held menu closes; the tab's move ends; an open menu stays.
Cancel ==
    /\ chosen' = None /\ moving' = FALSE
    /\ CASE phase = "held" -> Close
         [] phase = "tabmove" -> phase' = "closed" /\ UNCHANGED <<hovered, decided>>
         [] OTHER -> UNCHANGED <<phase, hovered, decided>>
    /\ Did("cancel", "off")

Press == \E at \in Places : PressAt(at)
Move == \E at \in Places, way \in Ways : MoveTo(at, way)
Lift == \E at \in Places : LiftAt(at)
Key == \E k \in Keys : KeyPress(k)

NextWith(P, M, L, K) == P \/ M \/ L \/ K \/ Cancel
Next == NextWith(Press, Move, Lift, Key)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in Phases
    /\ hovered \in Rows \cup {None}
    /\ chosen \in Rows \cup {None}
    /\ moving \in BOOLEAN
    /\ decided \in BOOLEAN
    /\ last.op \in {"init", "press", "move", "side", "lift", "cancel"} \cup Keys
    /\ last.at \in Places /\ last.from \in Phases /\ last.decided \in BOOLEAN /\ last.lit \in Rows \cup {None}

\* Only a click on the selected AI's tab, with no menu up, opens the menu.
OpensOnlyOnTheActiveTab == last.op = "press" /\ last.from \in {"closed", "tabmove"} /\ phase \in Shows => last.at = "active"

\* A session is picked only by a lift on a row of a held menu, or by Enter on the lit row of an open one.
PickOnlyFromTheMenu ==
    chosen # None => \/ last.op = "lift" /\ last.from = "held" /\ last.at = chosen
                     \/ last.op = "enter" /\ last.from = "open" /\ last.lit = chosen

\* A click on the tab (a lift off the rows, never gone down onto the menu) leaves the menu open.
AClickLeavesItOpen == last.op = "lift" /\ last.from = "held" /\ ~last.decided /\ last.at \notin Rows => phase = "open"

\* No lift leaves a menu held.
LiftNeverHolds == last.op = "lift" => phase # "held"

\* A press off the rows of an open menu closes it.
PressOffTheRowsCloses == last.op = "press" /\ last.from = "open" /\ last.at \notin Rows => phase = "closed"

\* Escape closes an open menu.
EscapeCloses == last.op = "esc" /\ last.from = "open" => phase = "closed"

\* An arrow lights the next row up or down, the top one when none was lit, and stops at the ends: never wraps.
ArrowsStepOneRow ==
    last.op \in {"up", "down"} /\ last.from = "open" =>
        IF last.lit = None THEN hovered = Order[1]
        ELSE LET i == Idx(last.lit) IN
             hovered = Order[IF last.op = "down" THEN Min(i + 1, Len(Order)) ELSE Max(i - 1, 1)]

\* A press that became the tab's move never picks, and never shows the menu again before the lift.
TabMoveNeverChooses == moving => phase \notin Shows /\ chosen = None

\* A move sideways from a held menu not yet decided is the tab's move: the menu is gone.
SidewaysIsTheTabsMove == last.op = "side" /\ last.from = "held" /\ ~last.decided => phase = "tabmove"

\* Once the press went down onto the menu, a slide sideways (across a wide row) keeps the menu: the tab never moves.
DecidedStaysTheMenu == last.op = "side" /\ last.from = "held" /\ last.decided => phase = "held"

\* Only a menu that shows lights a row.
LitOnlyWhileShown == hovered # None => phase \in Shows
=============================================================================
