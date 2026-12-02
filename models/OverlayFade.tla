------------------------------ MODULE OverlayFade ------------------------------
(***************************************************************************)
(* The overlay's fade on Windows: nexus::OverlayFade (src/overlay_fade.h). *)
(* main.cpp asks it to fade in after the show's first frame, to fade out  *)
(* at a hide, and steps it at each frame's end, hiding the window when a  *)
(* fade out ends.                                                          *)
(*                                                                         *)
(*   phase     Hidden, In, Shown or Out (FadePhase)                        *)
(*   p         the progress, 0 (hidden) to N (shown), in steps of 1/N of  *)
(*             the fade's duration (OverlayFade::progress times N)         *)
(*   last      history: the operation just done and the progress before it *)
(*                                                                         *)
(* Operations: FadeIn (the show's first frame, or the hotkey during a      *)
(* fade out), FadeOut (a hide), Step(k) (a frame k steps of time after the *)
(* last; a long frame is more than N), and Hide (hidden at once, before    *)
(* the show's first frame).                                                *)
(*                                                                         *)
(* Restart is the fault the witness shows the properties catch: a fade in *)
(* that starts from 0 when it turns a fade out round, so the overlay       *)
(* blinks out and fades in again.                                          *)
(***************************************************************************)
EXTENDS Naturals, TLC

CONSTANTS N, Restart

ASSUME N \in Nat /\ N >= 1 /\ Restart \in BOOLEAN

VARIABLES phase, p, last

vars == <<phase, p, last>>

Phases == {"Hidden", "In", "Shown", "Out"}
Ops == {"init", "in", "out", "step", "hide"}

TypeOK ==
    /\ phase \in Phases
    /\ p \in 0..N
    /\ last \in [op : Ops, from : 0..N]

Init ==
    /\ phase = "Hidden"
    /\ p = 0
    /\ last = [op |-> "init", from |-> 0]

Min(a, b) == IF a < b THEN a ELSE b

\* A start in the direction it is going changes nothing (OverlayFade::fadeIn when In or Shown).
FadeIn ==
    /\ phase \in {"Hidden", "Out"}
    /\ phase' = "In"
    /\ p' = IF phase = "Hidden" \/ Restart THEN 0 ELSE p
    /\ last' = [op |-> "in", from |-> p]

FadeOut ==
    /\ phase \in {"In", "Shown"}
    /\ phase' = "Out"
    /\ p' = p
    /\ last' = [op |-> "out", from |-> p]

\* A frame k steps of time after the last. A fade that reaches its end goes to Shown or Hidden; time passing changes
\* nothing when it is not fading.
Step(k) ==
    /\ LET q == IF phase = "In" THEN Min(p + k, N)
                ELSE IF phase = "Out" THEN (IF p > k THEN p - k ELSE 0)
                ELSE p
       IN /\ p' = q
          /\ phase' = IF phase = "In" /\ q = N THEN "Shown"
                      ELSE IF phase = "Out" /\ q = 0 THEN "Hidden"
                      ELSE phase
    /\ last' = [op |-> "step", from |-> p]

Hide ==
    /\ phase' = "Hidden"
    /\ p' = 0
    /\ last' = [op |-> "hide", from |-> p]

Next ==
    \/ FadeIn
    \/ FadeOut
    \/ \E k \in 0..(N + 1) : Step(k)
    \/ Hide

\* Frames keep coming while it fades (main.cpp asks for one at each step).
Spec == Init /\ [][Next]_vars /\ WF_vars(Step(1))

\* --- Invariants ---

\* The ends are where the phase says: shown is wholly opaque, hidden wholly clear.
ShownIsWhole == phase = "Shown" => p = N
HiddenIsClear == phase = "Hidden" => p = 0

\* --- Properties ---

\* No jump: turning a fade round starts from where it is; only Hide (no frame shown yet) drops to clear at once.
NoJump == [][last'.op \in {"in", "out"} => p' = p]_vars
\* Time moves a fade one way only: up while fading in, down while fading out.
OneWay == [][last'.op = "step" =>
                /\ (phase = "In" => p' >= p)
                /\ (phase = "Out" => p' <= p)
                /\ (phase \in {"Hidden", "Shown"} => p' = p /\ phase' = phase)]_vars
\* No frame overshoots: a step ends in the range, and lands on the end it reaches.
NoOvershoot == [][last'.op = "step" => p' \in 0..N]_vars
\* A fade ends or is turned round: never stuck between.
FadeInEnds == phase = "In" ~> phase # "In"
FadeOutEnds == phase = "Out" ~> phase # "Out"
=============================================================================
