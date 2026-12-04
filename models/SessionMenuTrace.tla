--------------------------- MODULE SessionMenuTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* nexus::SessionMenuGesture (src/account_menu.h) is a behaviour of        *)
(* SessionMenu.tla.                                                        *)
(*                                                                         *)
(* tests/model/session_menu_walk.cpp drives the gesture over a fixed       *)
(* layout (the selected tab, another tab, three rows under the first, and  *)
(* the rest of the window) with a seeded random walk of presses, moves,    *)
(* lifts, keys and cancels, and writes SessionMenuTraceData.tla beside     *)
(* this module: Trace, one record per step, the event (where it is, and    *)
(* for a move how far it went from the press: still, down or sideways)    *)
(* and the gesture after it (its phase, the row lit, the row picked,       *)
(* decided).                                                               *)
(*                                                                         *)
(* Each step pins the spec's next state to the record and takes the        *)
(* action the record names. A step the spec cannot take to that state has  *)
(* no successor, which TLC reports as a deadlock.                          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, SessionMenuTraceData

VARIABLES phase, hovered, chosen, moving, decided, last, l

M == INSTANCE SessionMenu WITH Order <- <<"r1", "r2", "r3">>, None <- "none"

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

traceVars == <<phase, hovered, chosen, moving, decided, last, l>>

Pin(s) == phase' = s.phase /\ hovered' = s.hovered /\ chosen' = s.chosen /\ decided' = s.decided

Step(s) ==
    CASE s.op = "press"  -> M!PressAt(s.at)
      [] s.op = "move"   -> M!MoveTo(s.at, s.way)
      [] s.op = "lift"   -> M!LiftAt(s.at)
      [] s.op = "key"    -> M!KeyPress(s.key)
      [] s.op = "cancel" -> M!Cancel
      [] OTHER           -> FALSE

TraceInit == l = 1 /\ M!Init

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
ArrowsStepOneRow == M!ArrowsStepOneRow
TabMoveNeverChooses == M!TabMoveNeverChooses
SidewaysIsTheTabsMove == M!SidewaysIsTheTabsMove
DecidedStaysTheMenu == M!DecidedStaysTheMenu
LitOnlyWhileShown == M!LitOnlyWhileShown
=============================================================================
