----------------------------- MODULE FramePacer -----------------------------
(***************************************************************************)
(* nexus core, layer 8: when the window is asked for a frame               *)
(* (core/window/frame_pacer.h). Each tick of the display makes a frame     *)
(* due; one is in flight at a time; an answer counts for that one only.    *)
(*                                                                         *)
(* Mode "pacer" is the code. The reversed witnesses (witnesses/):          *)
(*   "twoinflight"  asks again before the answer (OneInFlight)             *)
(*   "lostdue"      drops a tick that comes while a frame is in flight     *)
(*                  (TickKept)                                             *)
(*   "freerun"      asks with no tick of the display (NoMoreThanTicks)     *)
(*   "stale"        takes an answer for another frame (AnswersInFlight)    *)
(*   "blank"        takes "unchanged" with no surface up (NeverBlank)      *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxFrames, Mode

ASSUME Mode \in {"pacer", "twoinflight", "lostdue", "freerun", "stale", "blank"}

VARIABLES
    due,        \* a tick of the display not yet asked for
    inFlight,   \* the frame asked for and not answered, 0 for none
    hasSurface, \* the window has given a surface
    frame,      \* the last frame number used
    \* What the rules are about, kept beside the machine:
    credit,     \* ticks of the display that no frame was asked for yet, as one: due, before any drop
    outstanding,\* frames asked for and not answered
    unpaid,     \* sticky: a frame was asked for with no tick
    wrong,      \* sticky: an answer was taken for a frame not in flight
    blank       \* sticky: "unchanged" was taken with no surface up

vars == <<due, inFlight, hasSurface, frame, credit, outstanding, unpaid, wrong, blank>>

Init ==
    /\ due = FALSE /\ inFlight = 0 /\ hasSurface = FALSE /\ frame = 0
    /\ credit = FALSE /\ outstanding = 0 /\ unpaid = FALSE /\ wrong = FALSE /\ blank = FALSE

DisplayTick ==
    /\ due' = IF Mode = "lostdue" /\ inFlight # 0 THEN due ELSE TRUE
    /\ credit' = TRUE
    /\ UNCHANGED <<inFlight, hasSurface, frame, outstanding, unpaid, wrong, blank>>

\* The loop asks for frame number f, the next one; asked or not, the number is used (Presenter::tick_frame counts it).
Take ==
    /\ frame < MaxFrames
    /\ frame' = frame + 1
    /\ IF (due \/ Mode = "freerun") /\ (inFlight = 0 \/ Mode = "twoinflight")
       THEN /\ due' = FALSE
            /\ credit' = FALSE
            /\ inFlight' = frame'
            /\ outstanding' = outstanding + 1
            /\ unpaid' = (unpaid \/ ~credit)
       ELSE UNCHANGED <<due, credit, inFlight, outstanding, unpaid>>
    /\ UNCHANGED <<hasSurface, wrong, blank>>

Answer(f, kind) ==
    /\ f \in 1..frame
    /\ LET ours == inFlight # 0 /\ f = inFlight
           taken == /\ ours \/ (Mode = "stale" /\ inFlight # 0)
                    /\ kind = "surface" \/ hasSurface \/ Mode = "blank"
       IN IF taken
          THEN /\ inFlight' = 0
               /\ hasSurface' = TRUE
               /\ outstanding' = IF outstanding > 0 THEN outstanding - 1 ELSE 0
               /\ wrong' = (wrong \/ ~ours)
               /\ blank' = (blank \/ (kind = "unchanged" /\ ~hasSurface))
          ELSE UNCHANGED <<inFlight, hasSurface, outstanding, wrong, blank>>
    /\ UNCHANGED <<due, frame, credit, unpaid>>

Next ==
    \/ DisplayTick
    \/ Take
    \/ \E f \in 1..MaxFrames, kind \in {"surface", "unchanged"} : Answer(f, kind)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ due \in BOOLEAN /\ hasSurface \in BOOLEAN /\ credit \in BOOLEAN
    /\ inFlight \in 0..MaxFrames /\ frame \in 0..MaxFrames /\ outstanding \in 0..MaxFrames
    /\ unpaid \in BOOLEAN /\ wrong \in BOOLEAN /\ blank \in BOOLEAN

OneInFlight == outstanding <= 1 /\ (outstanding = 1) = (inFlight # 0)
TickKept == credit = due
NoMoreThanTicks == ~unpaid
AnswersInFlight == ~wrong
NeverBlank == ~blank
=============================================================================
