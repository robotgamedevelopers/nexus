------------------------- MODULE ToggleMotionTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real                 *)
(* nexus::ToggleMotion is a behaviour of ToggleMotion.tla.                 *)
(*                                                                         *)
(* tests/model/toggle_motion_walk.cpp drives it with a seeded random walk  *)
(* over a stand-in window that carries out its answers as main.cpp does,   *)
(* with a clock that moves by steps drawn from the seed, and writes        *)
(* ToggleMotionTraceData.tla beside this module. Each record is the input  *)
(* (show, reveal, frame or hide; whether by the hotkey; whether the        *)
(* profile's timing animates it) and the state after it: the motion's      *)
(* phase, whether the window is on the screen, and the level seen (its     *)
(* alpha in 1000ths). The level a reveal or a frame reaches is the         *)
(* record's: time is the code's.                                           *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, ToggleMotionTraceData

CONSTANT N

VARIABLES phase, onScreen, level, animate, last, l

T == INSTANCE ToggleMotion

ASSUME Len(Trace) >= 1 /\ Trace[1].op = "init"

Matches(k) ==
    LET s == Trace[k] IN
    /\ phase = s.phase
    /\ onScreen = s.onScreen
    /\ level = s.level

TraceMatches == Matches(l)

Step(s) ==
    /\ s.op \in {"reveal", "frame"} => level' = s.level
    /\ CASE s.op = "show"   -> T!Show(s.hotkey, s.timed)
         [] s.op = "reveal" -> T!Reveal
         [] s.op = "frame"  -> T!Frame
         [] s.op = "hide"   -> T!Hide(s.hotkey, s.timed)
         [] OTHER           -> FALSE

traceVars == <<phase, onScreen, level, animate, last, l>>

TraceInit == l = 1 /\ T!Init

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* ToggleMotion's spec (without its fairness, which a finite trace cannot meet) and its properties, checked on the trace
ToggleSpec == T!SafeSpec
TypeOK == T!TypeOK
VeiledIsDark == T!VeiledIsDark
OffIsStill == T!OffIsStill
StillIsWhole == T!StillIsWhole
MovesOnScreen == T!MovesOnScreen
OnlyTheHotkeyMoves == T!OnlyTheHotkeyMoves
OnlyTheHotkeyVeilsToAnimate == T!OnlyTheHotkeyVeilsToAnimate
OnlyAShowShows == T!OnlyAShowShows
InRises == T!InRises
OutFalls == T!OutFalls

=============================================================================
