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
(* "keyed", the light one step from the shown row (Down the next, Up the   *)
(* previous: "always go +1 or -1 from the current session", Glenn,         *)
(* 2026-12-05); open, they move the light as Up and Down                   *)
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
(* A Command tab key (TabKey: Command-Left/Right, the tab before or     *)
(* after, stopping at the ends; TabTo: Command-1/2/3, a tab by number)     *)
(* selects its tab as it always does, across every tab group (Tabs: two    *)
(* AIs' and a terminal's). With the menu open, or following since such a  *)
(* key found it open, the menu follows the selection when FollowsTabStep   *)
(* (ui_flags session_menu_follows_tab_step): on an AI's tab it opens under *)
(* it, keyed, the shown row lit; on the terminal none shows; nothing of    *)
(* the menu left behind is applied. follow lasts until Command is let go   *)
(* (Release). (Glenn, 2026-12-04: "holding cmd, if you go left/right, and  *)
(* you already have an ai session menu open, for each AI tab you select,   *)
(* open its session menu too when selected. close when not selected.       *)
(* stick with standard cmd-left/right behavior (all tab groups)"; asked    *)
(* whether it lasts while Command is held, "correct."; "when i go          *)
(* cmd-1/2/3, if i have had a session menu up, and have not let go of cmd, *)
(* and the tab selected is an AI, open its session menu. thx".) ai is the  *)
(* selected tab, home the one the menu first opened on, menuAI the one it  *)
(* drops from (None while it does not show), shownOf each AI's shown row.  *)
(* Escape goes back to home. SelectAI is a click selecting a tab while no  *)
(* menu shows. Plain Left and Right are no keys of the menu ("skip the     *)
(* left/right without cmd"): "other".                                      *)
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

CONSTANTS Order, None, WrapRows, FollowsTabStep

\* WrapRows is ui_flags session_menu_wrap_sessions, read each frame: whether Up and Down wrap at the ends of the rows
\* (shipped true since 2026-12-05: "let's add wrapping around"; false before: "maybe it should not wrap. yes.").
\* FollowsTabStep is ui_flags session_menu_follows_tab_step (shipped true): whether the menu follows a Command tab key. A
\* run checks one setting of each.
ASSUME WrapRows \in BOOLEAN /\ FollowsTabStep \in BOOLEAN

\* The rows the configurations check, top to bottom (a .cfg cannot write a sequence: Order <- ThreeRows).
ThreeRows == <<"r1", "r2", "r3">>
TouchRows == <<"hide_mode", "picker:model", "picker:effort", "r1", "r2">>
TouchKeys == {"hide_mode", "picker:model", "picker:effort"}

Rows == {Order[i] : i \in 1..Len(Order)}
\* The tabs in the strip's order: two AIs' and a terminal's between them. Command-Left/Right wrap round the ends (the
\* shipped tab_navigation_wrap true, since 2026-12-09: "can you please make it so that the tab menu left/right wraps
\* around selection", "in all cases, including with menu open"; a person's false, which stops them, is not modelled).
TabOrder == <<"a1", "t", "a2">>
Tabs == {TabOrder[i] : i \in 1..Len(TabOrder)}
AIs == {"a1", "a2"}
TIdx(a) == CHOOSE i \in 1..Len(TabOrder) : TabOrder[i] = a
TabOps == {"tableft", "tabright", "tabto"}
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
Beside(a, d) == TabOrder[IF d = "right" THEN (TIdx(a) % Len(TabOrder)) + 1
                         ELSE IF TIdx(a) = 1 THEN Len(TabOrder) ELSE TIdx(a) - 1]

VARIABLES phase, hovered, chosen, moving, decided, keyed, shownOf, ai, home, menuAI, follow, last

vars == <<phase, hovered, chosen, moving, decided, keyed, shownOf, ai, home, menuAI, follow, last>>

\* The row the selected AI's tab shows (None on the terminal).
shownRow == IF ai \in AIs THEN shownOf[ai] ELSE None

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
    /\ follow = FALSE
    /\ last = [op |-> "init", at |-> "off", from |-> "closed", decided |-> FALSE, lit |-> None, shown |-> shownOf,
               keyed |-> FALSE, ai |-> ai, home |-> ai, follow |-> FALSE]

Did(op, at) == last' = [op |-> op, at |-> at, from |-> phase, decided |-> decided, lit |-> hovered, shown |-> shownOf,
                        keyed |-> keyed, ai |-> ai, home |-> home, follow |-> follow]

\* What follows every pointer and key step (the host's part): the selected AI's tab shows the row picked, if any; keyed
\* lasts while the menu stays open; Escape on the open menu goes back to the tab it first opened on; a menu that comes
\* up remembers the tab as home and drops from it.
FollowWith(back) ==
    /\ shownOf' = IF chosen' # None /\ chosen' \notin TouchKeys THEN [shownOf EXCEPT ![ai] = chosen'] ELSE shownOf
    /\ keyed' = (keyed /\ phase' = "open")
    /\ ai' = IF back /\ last'.op = "esc" /\ phase = "open" THEN home ELSE ai
    /\ home' = IF phase \notin Shows THEN ai ELSE home
    /\ menuAI' = IF phase' \in Shows THEN (IF phase \in Shows THEN menuAI ELSE ai) ELSE None
    /\ UNCHANGED follow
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
           ELSE /\ phase' = IF at = "active" /\ ai \in AIs THEN "held" ELSE "closed"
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
\* other key is taken and does nothing (modal). A held Up or Down's repeat (ui_flags session_menu_repeats) is one more
\* KeyPress of that key, so it needs no action of its own; a repeat of any other key is dropped in view.cpp
\* routeSessionMenu before it reaches the gesture, and is no event here.
KeyPress(k) ==
    /\ moving' = FALSE
    /\ IF phase = "open"
         THEN CASE k \in {"up", "down"} -> hovered' = Step(k) /\ chosen' = None /\ UNCHANGED <<phase, decided>>
                [] k = "enter" -> chosen' = hovered /\ Close
                [] k = "other" -> chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
                [] OTHER -> chosen' = None /\ Close
         ELSE chosen' = None /\ UNCHANGED <<phase, hovered, decided>>
    /\ Did(k, "off")

\* Command-Up (k "up") or Command-Down. Closed: the menu opens, keyed, the row one step from the shown one lit, the way
\* the key points, as an arrow steps. Open: the light moves, as the arrows move it. Held or a tab's move: nothing. Never
\* a pick: the shown row stays.
\* The tabs' part of a command key: a menu it opens remembers the tab as home and drops from it.
CmdFollow ==
    /\ home' = IF phase = "closed" THEN ai ELSE home
    /\ menuAI' = IF phase = "closed" /\ phase' = "open" THEN ai ELSE menuAI
    /\ UNCHANGED <<ai, follow>>

CmdKey(k) ==
    /\ chosen' = None
    /\ CASE phase = "closed" /\ ai \in AIs ->
              phase' = "open" /\ hovered' = Stepped(shownRow, k) /\ keyed' = TRUE /\ decided' = FALSE
         [] phase = "open" -> hovered' = Step(k) /\ UNCHANGED <<phase, decided, keyed>>
         [] OTHER -> UNCHANGED <<phase, hovered, decided, keyed>>
    /\ UNCHANGED <<moving, shownOf>>
    /\ CmdFollow
    /\ Did(IF k = "up" THEN "cmdup" ELSE "cmddown", "off")

\* A Command tab key selects tab `to` (op: tableft, tabright, tabto), as it always does; the shown sessions stay. With the
\* menu open, or following, and FollowsTabStep, the menu follows: open under `to`, keyed, its shown row lit, home there,
\* when `to` is an AI's; none on the terminal; follow stays on until Release. Not following, a menu that shows closes.
\* The same tab again changes nothing. A press held on the menu, or a tab's move, takes no tab key here.
TabWith(to, op) ==
    LET on == FollowsTabStep /\ (phase = "open" \/ follow) IN
    /\ phase \in {"closed", "open"}
    /\ chosen' = None
    /\ follow' = on
    /\ IF to = ai
         THEN UNCHANGED <<phase, hovered, decided, keyed, ai, home, menuAI>>
         ELSE /\ ai' = to
              /\ home' = to
              /\ decided' = FALSE
              /\ IF on /\ to \in AIs
                   THEN phase' = "open" /\ hovered' = shownOf[to] /\ keyed' = TRUE /\ menuAI' = to
                   ELSE phase' = "closed" /\ hovered' = None /\ keyed' = FALSE /\ menuAI' = None
    /\ UNCHANGED <<moving, shownOf>>
    /\ Did(op, to)
TabKey(d) == TabWith(Beside(ai, d), IF d = "left" THEN "tableft" ELSE "tabright")
TabTo(t) == TabWith(t, "tabto")

\* Command pressed or let go: the menu follows no more.
Release ==
    /\ follow' = FALSE
    /\ chosen' = None
    /\ UNCHANGED <<phase, hovered, moving, decided, keyed, shownOf, ai, home, menuAI>>
    /\ Did("release", "off")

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
    /\ UNCHANGED <<moving, ai, home, follow>>
    /\ Did(a, "off")
PassKey(a) == PassWith(a, a \in Passes)

\* Another tab is selected by a click while no menu shows.
SelectAI(a) ==
    /\ phase \notin Shows
    /\ ai' = a
    /\ home' = a
    /\ chosen' = None
    /\ UNCHANGED <<phase, hovered, moving, decided, keyed, shownOf, menuAI, follow>>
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
TabStep == (\E d \in {"left", "right"} : TabKey(d)) \/ (\E t \in Tabs : TabTo(t)) \/ Release
Select == \E a \in Tabs : SelectAI(a)
Pass == \E a \in Actions : PassKey(a)

NextWithPass(P, M, L, K, C, A, F, B) == ((P \/ M \/ L \/ K \/ Cancel) /\ F) \/ C \/ A \/ Select \/ B
NextWithAll(P, M, L, K, C, A, F) == NextWithPass(P, M, L, K, C, A, F, Pass)
NextWithCommand(P, M, L, K, C) == NextWithAll(P, M, L, K, C, TabStep, Follow)
NextWith(P, M, L, K) == NextWithCommand(P, M, L, K, Command)
Next == NextWith(Press, Move, Lift, Key)
Spec == Init /\ [][Next]_vars

\* The touch-opened menu uses the same gesture. The three extra rows run
\* bindings in the window, which must leave every AI's session in place.
TouchInit == Init /\ shownOf \in [AIs -> (Rows \ TouchKeys)]
TouchNext == (Press \/ Move \/ Lift \/ Cancel \/ Key) /\ Follow
TouchSpec == TouchInit /\ [][TouchNext]_vars
TouchesKeepSessions == chosen \in TouchKeys => shownOf = last.shown

TypeOK ==
    /\ phase \in Phases
    /\ hovered \in Rows \cup {None}
    /\ chosen \in Rows \cup {None}
    /\ moving \in BOOLEAN
    /\ decided \in BOOLEAN
    /\ keyed \in BOOLEAN
    /\ shownOf \in [AIs -> Rows]
    /\ ai \in Tabs /\ home \in Tabs /\ menuAI \in AIs \cup {None} /\ follow \in BOOLEAN
    /\ last.op \in {"init", "press", "move", "side", "lift", "cancel", "select", "release"} \cup Keys \cup CmdOps \cup
                   TabOps \cup Actions
    /\ last.at \in Places \cup Tabs /\ last.from \in Phases /\ last.decided \in BOOLEAN /\ last.lit \in Rows \cup {None}
    /\ last.shown \in [AIs -> Rows] /\ last.keyed \in BOOLEAN /\ last.ai \in Tabs /\ last.home \in Tabs
    /\ last.follow \in BOOLEAN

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

\* Command-Up or Command-Down on a closed menu, on an AI's tab, opens it, keyed, with the light one step from the shown
\* session, the way the key points (Glenn, 2026-12-05: "always go +1 or -1 from the current session"), and the shown
\* session unchanged ("The tick stays on the current session."). The name is the property's from before, when the shown
\* session itself was lit; the traces and the witness bind it by that name.
CommandOpensOnTheShown ==
    last.op \in CmdOps /\ last.from = "closed" /\ last.ai \in AIs =>
        /\ phase = "open" /\ keyed /\ shownOf = last.shown
        /\ hovered = Stepped(last.shown[last.ai], IF last.op = "cmddown" THEN "down" ELSE "up")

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

\* The menu always drops from the selected tab, an AI's.
MenuUnderTheSelectedAI == phase \in Shows => menuAI = ai /\ ai \in AIs

\* A Command tab key selects its tab as it always does: Command-Left/Right the tab beside, round the ends (the last
\* from the first, the first from the last); no session changes anywhere.
TabKeyIsStandard ==
    last.op \in TabOps =>
        /\ ai = last.at /\ shownOf = last.shown
        /\ last.op = "tableft" => last.at = Beside(last.ai, "left")
        /\ last.op = "tabright" => last.at = Beside(last.ai, "right")

\* The menu follows a tab key that found it open, or followed since: under the tab selected when it is an AI's, keyed,
\* its shown session lit; none on the terminal. Otherwise (not following, or FollowsTabStep off) a tab key that changes
\* the selection leaves no menu.
MenuFollowsTheTab ==
    last.op \in TabOps /\ ai # last.ai =>
        IF FollowsTabStep /\ (last.from = "open" \/ last.follow) /\ ai \in AIs
          THEN phase = "open" /\ keyed /\ hovered = shownOf[ai] /\ menuAI = ai /\ follow
          ELSE phase = "closed" /\ menuAI = None

\* A tab key that finds no menu open and is not following opens none and starts no following.
NoFollowUnasked == last.op \in TabOps /\ last.from # "open" /\ ~last.follow => phase = "closed" /\ ~follow

\* Following lasts until Command is let go: a tab key that finds the menu open or following, wherever it lands, keeps it.
FollowLastsWhileHeld ==
    /\ last.op \in TabOps /\ (last.from = "open" \/ last.follow) /\ FollowsTabStep => follow
    /\ last.op = "release" => ~follow

\* An open menu is modal for keys: any other key leaves it open with the same light.
OpenIsModal == last.op = "other" /\ last.from = "open" => phase = "open" /\ hovered = last.lit

\* Only Enter, Escape, a press off the rows, a listed window action and a tab key close an open menu: every other
\* binding is taken.
OnlyListedLeave == last.from = "open" /\ phase = "closed" => last.op \in {"enter", "esc", "press"} \cup Passes \cup TabOps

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
