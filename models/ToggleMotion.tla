---------------------------- MODULE ToggleMotion ----------------------------
(***************************************************************************)
(* The system hotkey's zoom and fade on the overlay: nexus::ToggleMotion   *)
(* (src/toggle_motion.h), with the window main.cpp carries it out on.      *)
(* Glenn, 2026-12-04: "get it back, and lock that in. we don't lose        *)
(* that."                                                                  *)
(*                                                                         *)
(*   phase    still, veiled (ordered in at alpha 0 until nexus's own frame *)
(*            is drawn on it), in (the hotkey's show), out (the hotkey's   *)
(*            hide)                                                        *)
(*   onScreen the window is on the screen (prAppWindowIsVisible)           *)
(*   level    how much of it is seen: its alpha, 0..N (N whole); its       *)
(*            scale goes with it (toggle_motion.h)                         *)
(*   animate  a veiled show is the hotkey's (and its durations are above   *)
(*            0)                                                           *)
(*   last     history: the input just handled, whether by the hotkey, and  *)
(*            whether the timing animates                                  *)
(*                                                                         *)
(* Inputs: a show and a hide (main.cpp carryOut), each the hotkey's or not *)
(* and with durations above 0 or not (`timed`); the reveal (nexus's frame  *)
(* drawn on the veiled window, main.cpp trace); a frame (beginFrame). Time *)
(* is abstract: a frame moves the look any way the code's clock could, in  *)
(* the motion's direction.                                                 *)
(*                                                                         *)
(* AppKit's own animation (before fd33e8d2) broke two of these: it drew    *)
(* the panel growing in before nexus's frame (VeiledIsDark,                *)
(* witnesses/WToggleStaleFrame) and left it on screen fading after nexus   *)
(* had hidden it (StillIsWhole, witnesses/WToggleAfterimage).              *)
(***************************************************************************)
EXTENDS Naturals, TLC

CONSTANT N      \* the seen levels: 0 nothing, N whole

VARIABLES phase, onScreen, level, animate, last

vars == <<phase, onScreen, level, animate, last>>

Phases == {"still", "veiled", "in", "out"}
Ops == {"init", "show", "reveal", "frame", "hide"}

TypeOK ==
    /\ phase \in Phases
    /\ onScreen \in BOOLEAN
    /\ level \in 0..N
    /\ animate \in BOOLEAN
    /\ last \in [op : Ops, hotkey : BOOLEAN, timed : BOOLEAN]

\* Launch: nothing on the screen, nothing moving.
Init ==
    /\ phase = "still"
    /\ onScreen = FALSE
    /\ level = 0
    /\ animate = FALSE
    /\ last = [op |-> "init", hotkey |-> FALSE, timed |-> FALSE]

Did(op, hotkey, timed) == last' = [op |-> op, hotkey |-> hotkey, timed |-> timed]

\* ToggleMotion::show. Fading out: the hotkey zooms it back in from its level; any other show (or durations of 0) makes
\* it whole at once, on screen. Off the screen: it is ordered in veiled, at alpha 0. On the screen otherwise: nothing.
ShowWith(hotkey, timed, veilLevel) ==
    /\ CASE phase = "out" ->
              IF hotkey /\ timed
                 THEN phase' = "in" /\ UNCHANGED <<onScreen, level, animate>>
                 ELSE phase' = "still" /\ level' = N /\ UNCHANGED <<onScreen, animate>>
         [] ~onScreen ->
              /\ phase' = "veiled"
              /\ onScreen' = TRUE
              /\ level' = veilLevel
              /\ animate' = (hotkey /\ timed)
         [] OTHER -> UNCHANGED <<phase, onScreen, level, animate>>
    /\ Did("show", hotkey, timed)

Show(hotkey, timed) == ShowWith(hotkey, timed, 0)

\* ToggleMotion::revealed: nexus's own frame is on the veiled window. The hotkey's show starts part of the way in (its
\* clock runs from the press, by at most a frame); any other is whole.
Reveal ==
    /\ phase = "veiled"
    /\ IF animate
          THEN \E l \in 0..N :
                  /\ level' = l
                  /\ phase' = IF l = N THEN "still" ELSE "in"
          ELSE phase' = "still" /\ level' = N
    /\ animate' = FALSE
    /\ UNCHANGED onScreen
    \* the show it reveals: the hotkey's with durations above 0 exactly when it animates
    /\ Did("reveal", animate, animate)

\* ToggleMotion::frame. In: the level rises, and at N the show is over. Out: it falls, and the frame it reaches 0 takes
\* the window off the screen.
FrameWith(Out) ==
    /\ phase \in {"in", "out"}
    /\ IF phase = "in"
          THEN \E l \in level..N :
                  /\ level' = l
                  /\ phase' = IF l = N THEN "still" ELSE "in"
                  /\ UNCHANGED onScreen
          ELSE Out
    /\ UNCHANGED animate
    /\ Did("frame", FALSE, FALSE)

OutStep ==
    \E l \in 0..level :
        /\ level' = l
        /\ phase' = IF l = 0 THEN "still" ELSE "out"
        /\ onScreen' = (l > 0)

Frame == FrameWith(OutStep)

\* ToggleMotion::hide. The hotkey's hide of a window on screen that nexus's frame is on (whole, or zooming in) fades out,
\* staying on screen; every other hide takes it off the screen now.
Hide(hotkey, timed) ==
    /\ IF hotkey /\ timed /\ onScreen /\ phase \in {"still", "in"}
          THEN phase' = "out" /\ UNCHANGED <<onScreen, level, animate>>
          ELSE phase' = "still" /\ onScreen' = FALSE /\ level' = 0 /\ animate' = FALSE
    /\ Did("hide", hotkey, timed)

\* A witness passes its broken action in place of the real one.
NextWith(S(_, _), R, F) ==
    \/ \E h, t \in BOOLEAN : S(h, t)
    \/ R
    \/ F
    \/ \E h, t \in BOOLEAN : Hide(h, t)

Next == NextWith(Show, Reveal, Frame)

\* The frame at which a motion ends: time passes, so a show reaches whole and a hide its end (showSeconds and
\* hideSeconds after they start).
Finish ==
    /\ phase \in {"in", "out"}
    /\ Frame
    /\ level' = IF phase = "in" THEN N ELSE 0

\* The reveal comes, and so does the frame that ends a motion: nexus draws a frame for each step while one moves.
Spec == Init /\ [][Next]_vars /\ WF_vars(Reveal) /\ WF_vars(Finish)

\* Without the fairness: what a finite code trace is checked against.
SafeSpec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* Properties

\* Before nexus's own frame is drawn on it, nothing of the window is seen: never a stale or blank frame.
VeiledIsDark == phase = "veiled" => level = 0

\* Off the screen nothing moves and nothing is seen: no afterimage.
OffIsStill == ~onScreen => phase = "still" /\ level = 0

\* A window at rest on the screen is whole: a show ends exactly at 1, and no hide leaves it part seen.
StillIsWhole == onScreen /\ phase = "still" => level = N

\* Whatever moves is on the screen.
MovesOnScreen == phase \in {"veiled", "in", "out"} => onScreen

\* Only the hotkey animates: a show or hide that starts moving is the hotkey's (a reveal starts the show its hotkey
\* asked for).
OnlyTheHotkeyMoves ==
    [][(phase' \in {"in", "out"} /\ phase \notin {"in", "out"}) => last'.hotkey]_vars
OnlyTheHotkeyVeilsToAnimate == [][animate' /\ ~animate => last'.hotkey]_vars

\* Only a show puts the window on the screen: launch shows nothing.
OnlyAShowShows == [][~onScreen /\ onScreen' => last'.op = "show"]_vars

\* The show's look never falls, and the hide's never rises.
InRises == [][phase = "in" /\ last'.op = "frame" => level' >= level]_vars
OutFalls == [][phase = "out" /\ last'.op = "frame" => level' <= level]_vars

\* The motion always ends: a show comes to rest whole, a hide off the screen.
Ends == phase # "still" ~> phase = "still"

=============================================================================
