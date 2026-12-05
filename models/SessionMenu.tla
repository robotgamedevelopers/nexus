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
(* phase it found, decided then, the row lit then, the shown row then and  *)
(* keyed then.                                                             *)
(*                                                                         *)
(* Command-Up and Command-Down (CmdKey) open the menu from the keyboard,   *)
(* "keyed", the shown row lit; open, they move the light as Up and Down    *)
(* do, stopping at the ends unless WrapRows; the shown row does not change *)
(* while the light moves. Enter shows the lit row; Escape closes and       *)
(* leaves the state as it was before the keys opened it. An open menu is   *)
(* modal for keys: any other key ("other") is taken and does nothing. A    *)
(* keyed menu keeps its light when the pointer moves off the rows.         *)
(* shownRow is the session the tab shows, which the host changes to the    *)
(* row picked (Follow); keyed lasts while the menu stays open. (Glenn,     *)
(* 2026-12-04: "OK cmd-up/down should show the menu under the AI, and      *)
(* select it there, so i know which session i'm using", "i then press      *)
(* enter to select", "or esc to abort"; on the ends, "up/down might not    *)
(* wrap either, i'll have to see how it feels. maybe it should not wrap.   *)
(* yes.", after "i want the up/down to wrap around, not clamp on           *)
(* sessions".)                                                             *)
(*                                                                         *)
(* Left and Right on the open menu (AIKey) select the AI tab before or     *)
(* after, not wrapping unless WrapAIs ("Do not wrap the selection          *)
(* left/right in the tab group for AIs": at the ends they do nothing), and *)
(* the menu moves under it, keyed, that AI's shown row lit (Glenn,         *)
(* 2026-12-04: "OK when I have sessions select menu up, left/right should  *)
(* go to prev/next AI and open up the session menu for that AI OK? this    *)
(* creates easy nav."). ai is the selected AI tab, home the one the menu   *)
(* first opened on, menuAI the one it drops from (None while it does not   *)
(* show), shownOf each AI's shown row. Escape goes back to home. SelectAI  *)
(* is the tab changing while no menu shows.                                *)
(*                                                                         *)
(* A window binding pressed on the open menu (PassKey) is one of Actions; *)
(* the listed ones (Passes: window.star session_menu_passes) close the     *)
(* menu and run as they do with it shut, on the selected AI's tab: no      *)
(* going home, and new_session shows a new session there (Glenn,           *)
(* 2026-12-04: "even while I have the menu open for the AI session menu,   *)
(* cmd-N should work"). An unlisted one is taken and does nothing. Only    *)
(* Enter, Escape, a press off the rows and a listed action close an open   *)
(* menu (OnlyListedLeave).                                                 *)
(*                                                                         *)
(* SessionMenuTrace.tla checks a random walk of the code against it        *)
(* (tests/model/session_menu_walk.cpp); witnesses/WSessionMenu*.tla are    *)
(* the reversed witnesses.                                                 *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Order, None, WrapRows, WrapAIs

\* WrapRows and WrapAIs are ui_flags session_menu_wrap_sessions and session_menu_wrap_ais, read each frame: whether Up
\* and Down wrap at the ends of the rows, and Left and Right at the ends of the AI tabs. Both ship false (Glenn,
\* 2026-12-04: "Do not wrap the selection left/right in the tab group for AIs"; "up/down might not wrap either, i'll
\* have to see how it feels. maybe it should not wrap. yes."). A run checks one setting of each.
ASSUME WrapRows \in BOOLEAN /\ WrapAIs \in BOOLEAN

\* The rows the configurations check, top to bottom (a .cfg cannot write a sequence: Order <- ThreeRows).
ThreeRows == <<"r1", "r2", "r3">>

Rows == {Order[i] : i \in 1..Len(Order)}
\* Two AI tabs, in the strip's order (other tabs are passed over: session_menu.h stepAITab, unit-tested).
AIOrder == <<"a1", "a2">>
AIs == {AIOrder[i] : i \in 1..Len(AIOrder)}
AIdx(a) == CHOOSE i \in 1..Len(AIOrder) : AIOrder[i] = a
\* The AI tab Left or Right goes to: none past the first or last (Glenn, 2026-12-04: "Do not wrap the selection
\* left/right in the tab group for AIs").
AtEnd(a, d) == ~WrapAIs /\ IF d = "right" THEN AIdx(a) = Len(AIOrder) ELSE AIdx(a) = 1
NextAI(a, d) == IF d = "right" THEN AIOrder[(AIdx(a) % Len(AIOrder)) + 1]
                ELSE AIOrder[IF AIdx(a) = 1 THEN Len(AIOrder) ELSE AIdx(a) - 1]
AIOps == {"aileft", "airight"}
Idx(r) == CHOOSE i \in 1..Len(Order) : Order[i] = r
Places == {"active", "other", "off"} \cup Rows
Ways == {"still", "down", "sideways"}
Keys == {"up", "down", "enter", "esc", "other"}
CmdOps == {"cmdup", "cmddown"}
Arrows == {"up", "down"} \cup CmdOps
\* Window bindings a key may run (a sample: hide_mode stands for every binding not listed), and the ones listed to pass
\* through an open menu (window.star _SESSION_MENU_PASSES).
Actions == {"new_session", "archive_session", "help", "hide_mode"}
Passes == {"new_session", "archive_session", "help"}
Phases == {"closed", "held", "open", "tabmove"}
Shows == {"held", "open"}
Min(a, b) == IF a < b THEN a ELSE b
Max(a, b) == IF a > b THEN a ELSE b

VARIABLES phase, hovered, chosen, moving, decided, keyed, shownOf, ai, home, menuAI, last

vars == <<phase, hovered, chosen, moving, decided, keyed, shownOf, ai, home, menuAI, last>>

\* The row the selected AI's tab shows.
shownRow == shownOf[ai]

Init ==
    /\ phase = "closed"
    /\ hovered = None
    /\ chosen = None
    /\ moving = FALSE
    /\ decided = FALSE
    /\ keyed = FALSE
    /\ shownOf \in [AIs -> Rows]
    /\ ai \in AIs
    /\ home = ai
    /\ menuAI = None
    /\ last = [op |-> "init", at |-> "off", from |-> "closed", decided |-> FALSE, lit |-> None, shown |-> shownOf,
               keyed |-> FALSE, ai |-> ai, home |-> ai]

Did(op, at) == last' = [op |-> op, at |-> at, from |-> phase, decided |-> decided, lit |-> hovered, shown |-> shownOf,
                        keyed |-> keyed, ai |-> ai, home |-> home]

\* What follows every pointer and key step (the host's part): the selected AI's tab shows the row picked, if any; keyed
\* lasts while the menu stays open; Escape on the open menu goes back to the tab it first opened on; a menu that comes
\* up remembers the tab as home and drops from it.
FollowWith(back) ==
    /\ shownOf' = IF chosen' # None THEN [shownOf EXCEPT ![ai] = chosen'] ELSE shownOf
    /\ keyed' = (keyed /\ phase' = "open")
    /\ ai' = IF back /\ last'.op = "esc" /\ phase = "open" THEN home ELSE ai
    /\ home' = IF phase \notin Shows THEN ai ELSE home
    /\ menuAI' = IF phase' \in Shows THEN (IF phase \in Shows THEN menuAI ELSE ai) ELSE None
Follow == FollowWith(TRUE)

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

\* The pointer moves. Open: the row under it is lit; off the rows, none is, but a keyed menu keeps its light. Held
\* and undecided, sideways past the threshold: the menu closes and
\* the tab moves. Held otherwise: the row under it is lit, and a move down past the threshold decides the press.
MoveTo(at, way) ==
    /\ chosen' = None
    /\ CASE phase = "open" ->
              /\ hovered' = (IF at \in Rows THEN at ELSE IF keyed THEN hovered ELSE None)
              /\ UNCHANGED <<phase, moving, decided>>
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

\* The row the arrow lights: one step up or down, wrapping at the ends; from none lit, the top going down and the
\* bottom going up.
Wrapped(lit, k) ==
    IF lit = None THEN (IF k = "down" THEN Order[1] ELSE Order[Len(Order)])
    ELSE IF k = "down" THEN Order[(Idx(lit) % Len(Order)) + 1]
    ELSE Order[IF Idx(lit) = 1 THEN Len(Order) ELSE Idx(lit) - 1]
\* The same without the wrap: the ends stay lit.
Clamped(lit, k) ==
    IF lit = None THEN (IF k = "down" THEN Order[1] ELSE Order[Len(Order)])
    ELSE IF k = "down" THEN Order[Min(Idx(lit) + 1, Len(Order))]
    ELSE Order[Max(Idx(lit) - 1, 1)]
Stepped(lit, k) == IF WrapRows THEN Wrapped(lit, k) ELSE Clamped(lit, k)
Step(k) == Stepped(hovered, k)

\* A key, which only an open menu takes: the arrows move the light, Enter picks the lit row, Escape closes, and any
\* other key is taken and does nothing (modal).
KeyPress(k) ==
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = Step(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k = "enter" -> chosen' = hovered /\ Close
                [] k = "other" -> chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
                [] OTHER -> chosen' = None /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

\* Command-Up (k "up") or Command-Down. Closed: the menu opens, keyed, the shown row lit. Open: the light moves, as the
\* arrows move it. Held or a tab's move: nothing. Never a pick: the shown row stays.
\* The tabs' part of a command key: a menu it opens remembers the tab as home and drops from it.
CmdFollow ==
    /\ home' = IF phase = "closed" THEN ai ELSE home
    /\ menuAI' = IF phase = "closed" THEN ai ELSE menuAI
    /\ UNCHANGED ai

CmdKey(k) ==
    /\ chosen' = None
    /\ CASE phase = "closed" ->
              phase' = "open" /\ hovered' = shownRow /\ keyed' = TRUE /\ decided' = FALSE
         [] phase = "open" -> hovered' = Step(k) /\ UNCHANGED <<phase, decided, keyed>>
         [] OTHER -> UNCHANGED <<phase, hovered, decided, keyed>>
    /\ UNCHANGED <<moving, shownOf>>
    /\ CmdFollow
    /\ Did(IF k = "up" THEN "cmdup" ELSE "cmddown", "off")

\* Left (d "left") or Right on the open menu: the AI tab that way is selected and the menu drops from it, keyed, its
\* shown row lit; past the first or last AI nothing changes. No session changes; home stays.
AIKey(d) ==
    /\ phase = "open"
    /\ IF AtEnd(ai, d)
         THEN UNCHANGED <<ai, menuAI, hovered, keyed>> /\ chosen' = None
         ELSE /\ ai' = NextAI(ai, d)
              /\ menuAI' = ai'
              /\ hovered' = shownOf[ai']
              /\ keyed' = TRUE
              /\ chosen' = None
    /\ UNCHANGED <<phase, moving, decided, shownOf, home>>
    /\ Did(IF d = "left" THEN "aileft" ELSE "airight", "off")

\* A window binding pressed on the open menu. Listed: the menu closes with nothing picked, on the AI it was under (no
\* going home), and the binding runs as with the menu shut: new_session shows a new session of that AI (some row: the
\* rows stand for its sessions), archive_session asks about the row lit (outside this model), help opens the help.
\* Unlisted: taken, and nothing changes.
PassWith(a, listed) ==
    /\ phase = "open"
    /\ chosen' = None
    /\ IF listed
         THEN /\ Close /\ keyed' = FALSE /\ menuAI' = None
              /\ IF a = "new_session" THEN shownOf' \in {[shownOf EXCEPT ![ai] = r] : r \in Rows} ELSE UNCHANGED shownOf
         ELSE UNCHANGED <<phase, hovered, decided, keyed, menuAI, shownOf>>
    /\ UNCHANGED <<moving, ai, home>>
    /\ Did(a, "off")
PassKey(a) == PassWith(a, a \in Passes)

\* Another tab is selected while no menu shows (a click on its tab, Command-Left/Right, a number key).
SelectAI(a) ==
    /\ phase \notin Shows
    /\ ai' = a
    /\ home' = a
    /\ chosen' = None
    /\ UNCHANGED <<phase, hovered, moving, decided, keyed, shownOf, menuAI>>
    /\ Did("select", "off")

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
Command == \E k \in {"up", "down"} : CmdKey(k)
AIStep == \E d \in {"left", "right"} : AIKey(d)
Select == \E a \in AIs : SelectAI(a)
Pass == \E a \in Actions : PassKey(a)

NextWithPass(P, M, L, K, C, A, F, B) == ((P \/ M \/ L \/ K \/ Cancel) /\ F) \/ C \/ A \/ Select \/ B
NextWithAll(P, M, L, K, C, A, F) == NextWithPass(P, M, L, K, C, A, F, Pass)
NextWithCommand(P, M, L, K, C) == NextWithAll(P, M, L, K, C, AIStep, Follow)
NextWith(P, M, L, K) == NextWithCommand(P, M, L, K, Command)
Next == NextWith(Press, Move, Lift, Key)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in Phases
    /\ hovered \in Rows \cup {None}
    /\ chosen \in Rows \cup {None}
    /\ moving \in BOOLEAN
    /\ decided \in BOOLEAN
    /\ keyed \in BOOLEAN
    /\ shownOf \in [AIs -> Rows]
    /\ ai \in AIs /\ home \in AIs /\ menuAI \in AIs \cup {None}
    /\ last.op \in {"init", "press", "move", "side", "lift", "cancel", "select"} \cup Keys \cup CmdOps \cup AIOps \cup Actions
    /\ last.at \in Places /\ last.from \in Phases /\ last.decided \in BOOLEAN /\ last.lit \in Rows \cup {None}
    /\ last.shown \in [AIs -> Rows] /\ last.keyed \in BOOLEAN /\ last.ai \in AIs /\ last.home \in AIs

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

\* An arrow, plain or with Command, on an open menu lights the next row up or down, stopping at the ends unless
\* WrapRows (the shipped setting stops: "maybe it should not wrap. yes."; before it, "i want the up/down to wrap around,
\* not clamp on sessions"); from none lit, the top going down and the bottom going up.
ArrowsClampUnlessWrap ==
    last.op \in Arrows /\ last.from = "open" =>
        hovered = Stepped(last.lit, IF last.op \in {"down", "cmddown"} THEN "down" ELSE "up")

\* Command-Up or Command-Down on a closed menu opens it, keyed, with the shown session lit ("so i know which session
\* i'm using").
CommandOpensOnTheShown == last.op \in CmdOps /\ last.from = "closed" => phase = "open" /\ keyed /\ hovered = shownRow

\* The session shown changes only by a pick, in the selected AI's tab alone: Enter on the lit row, or a lift on a row.
\* Moving the light, or the menu to another AI, never does.
ShownOnlyByPick ==
    shownOf # last.shown =>
        \/ last.op \in {"enter", "lift"} /\ shownOf = [last.shown EXCEPT ![last.ai] = chosen]
        \/ last.op = "new_session" /\ shownOf = [last.shown EXCEPT ![last.ai] = shownOf[last.ai]]

\* Escape on an open menu restores the state before it opened: closed, nothing lit, not keyed, every AI's session as it
\* was, and the tab it first opened on selected again.
EscapeRestores ==
    last.op = "esc" /\ last.from = "open" =>
        phase = "closed" /\ hovered = None /\ ~keyed /\ shownOf = last.shown /\ ai = last.home

\* The menu always drops from the selected AI's tab.
MenuUnderTheSelectedAI == phase \in Shows => menuAI = ai

\* Left or Right on the open menu selects the AI tab that way and the menu stays open, keyed, that AI's shown session
\* lit; unless WrapAIs, on the first AI Left, and on the last Right, changes nothing.
AIStepClampsUnlessWrap ==
    LET d == IF last.op = "aileft" THEN "left" ELSE "right" IN
    last.op \in AIOps /\ last.from = "open" =>
        /\ phase = "open"
        /\ IF AtEnd(last.ai, d)
             THEN ai = last.ai /\ hovered = last.lit /\ keyed = last.keyed
             ELSE ai = NextAI(last.ai, d) /\ keyed /\ hovered = shownOf[ai]

\* An open menu is modal for keys: any other key leaves it open with the same light.
OpenIsModal == last.op = "other" /\ last.from = "open" => phase = "open" /\ hovered = last.lit

\* Only Enter, Escape, a press off the rows and a listed window action close an open menu: every other binding is taken.
OnlyListedLeave == last.from = "open" /\ phase = "closed" => last.op \in {"enter", "esc", "press"} \cup Passes

\* A listed action on the open menu closes it on the AI it was under, nothing picked, every session as it was but the
\* new one new_session shows there; an unlisted one leaves the menu as it was.
PassClosesOnTheAI ==
    /\ last.op \in Passes /\ last.from = "open" =>
        /\ phase = "closed" /\ hovered = None /\ ~keyed /\ chosen = None /\ ai = last.ai
        /\ (last.op # "new_session" => shownOf = last.shown)
    /\ last.op \in Actions \ Passes /\ last.from = "open" =>
        phase = "open" /\ hovered = last.lit /\ ai = last.ai /\ shownOf = last.shown

\* A keyed menu is open and always lights a row (a live session): the pointer leaving the rows never takes it.
KeyedAlwaysLit == keyed => phase = "open" /\ hovered \in Rows

\* A press that became the tab's move never picks, and never shows the menu again before the lift.
TabMoveNeverChooses == moving => phase \notin Shows /\ chosen = None

\* A move sideways from a held menu not yet decided is the tab's move: the menu is gone.
SidewaysIsTheTabsMove == last.op = "side" /\ last.from = "held" /\ ~last.decided => phase = "tabmove"

\* Once the press went down onto the menu, a slide sideways (across a wide row) keeps the menu: the tab never moves.
DecidedStaysTheMenu == last.op = "side" /\ last.from = "held" /\ last.decided => phase = "held"

\* Only a menu that shows lights a row.
LitOnlyWhileShown == hovered # None => phase \in Shows
=============================================================================
