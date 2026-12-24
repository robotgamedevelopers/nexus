--------------------------- MODULE AppSessionMenuTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* DropMenu (app/window/drop_menu.h) is a behaviour of        *)
(* AppSessionMenu.tla.                                                        *)
(*                                                                         *)
(* app/window/tests/session_menu_walk.cpp drives the gesture over a fixed       *)
(* layout (the selected tab, another tab, three rows under the first, and  *)
(* the rest of the window) with a seeded random walk of presses, moves,    *)
(* lifts, keys and cancels, and writes AppSessionMenuTraceData.tla beside     *)
(* this module: Trace, one record per step, the event (where it is, and    *)
(* for a move how far it went from the press: still, down or sideways)    *)
(* and the gesture after it (its phase, the row lit, the row picked,       *)
(* decided, keyed, and the row the tab shows: the walk's host shows the   *)
(* row picked, as view.cpp routeSessionMenu's pick does), over two AI     *)
(* tabs and a terminal's: the selected one, home, the one the menu drops   *)
(* from, each AI's shown row, and whether the menu follows the Command tab *)
(* keys (the walk's host carries it with tabStep and goes home on Escape,  *)
(* as view.cpp followSessionMenu and routeSessionMenu do).                 *)
(*                                                                         *)
(* Each step pins the spec's next state to the record and takes the        *)
(* action the record names. A step the spec cannot take to that state has  *)
(* no successor, which TLC reports as a deadlock.                          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, AppSessionMenuTraceData

VARIABLES phase, hovered, chosen, moving, decided, keyed, shownOf, ai, home, menuAI, follow, last, l

\* The walk's settings (TraceWrapRows, TraceFollows: a pure function of its seed) are the spec's.
M == INSTANCE AppSessionMenu WITH Order <- <<"r1", "r2", "r3">>, None <- "none", WrapRows <- TraceWrapRows,
                               FollowsTabStep <- TraceFollows

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

traceVars == <<phase, hovered, chosen, moving, decided, keyed, shownOf, ai, home, menuAI, follow, last, l>>

Pin(s) == /\ phase' = s.phase /\ hovered' = s.hovered /\ chosen' = s.chosen /\ decided' = s.decided
          /\ keyed' = s.keyed /\ shownOf' = s.shown /\ ai' = s.ai /\ home' = s.home /\ menuAI' = s.menuAI
          /\ follow' = s.follow
          /\ s.told = menuAI'     \* what the window was told of the menu is what it is (drop_menu.h untold)

Step(s) ==
    CASE s.op = "press"  -> M!PressAt(s.at) /\ M!Follow
      [] s.op = "move"   -> M!MoveTo(s.at, s.way) /\ M!Follow
      [] s.op = "lift"   -> M!LiftAt(s.at) /\ M!Follow
      [] s.op = "key"    -> M!KeyPress(s.key) /\ M!Follow
      [] s.op = "cancel" -> M!Cancel /\ M!Follow
      [] s.op = "cmd"    -> M!CmdKey(s.key)
      [] s.op = "tab"    -> M!TabWith(s.at, s.key)
      [] s.op = "release" -> M!Release
      [] s.op = "select" -> M!SelectAI(s.ai)
      [] s.op = "pass"   -> M!PassKey(s.action)
      [] s.op = "gone"   -> M!Goes
      [] OTHER           -> FALSE

TraceInit == l = 1 /\ M!Init /\ shownOf = Trace[1].shown /\ ai = Trace[1].ai

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Pin(Trace[l + 1])
    /\ Step(Trace[l + 1])

\* The end of the trace: stutter, so that a trace read to its end is no deadlock.
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
OpensOnlyOnTheActiveTab == M!OpensOnlyOnTheActiveTab
PickOnlyFromTheMenu == M!PickOnlyFromTheMenu
AClickLeavesItOpen == M!AClickLeavesItOpen
LiftNeverHolds == M!LiftNeverHolds
PressOffTheRowsCloses == M!PressOffTheRowsCloses
EscapeCloses == M!EscapeCloses
ArrowsClampUnlessWrap == M!ArrowsClampUnlessWrap
CommandOpensOnTheShown == M!CommandOpensOnTheShown
ShownOnlyByPick == M!ShownOnlyByPick
EscapeRestores == M!EscapeRestores
OpenIsModal == M!OpenIsModal
OnlyListedLeave == M!OnlyListedLeave
PassClosesOnTheAI == M!PassClosesOnTheAI
KeyedAlwaysLit == M!KeyedAlwaysLit
MenuUnderTheSelectedAI == M!MenuUnderTheSelectedAI
TabKeyIsStandard == M!TabKeyIsStandard
MenuFollowsTheTab == M!MenuFollowsTheTab
NoFollowUnasked == M!NoFollowUnasked
FollowLastsWhileHeld == M!FollowLastsWhileHeld
TabMoveNeverChooses == M!TabMoveNeverChooses
SidewaysIsTheTabsMove == M!SidewaysIsTheTabsMove
DecidedStaysTheMenu == M!DecidedStaysTheMenu
LitOnlyWhileShown == M!LitOnlyWhileShown
=============================================================================
