------------------------------ MODULE TouchPan ------------------------------
(***************************************************************************)
(* A finger's drag as a pan on Android (src/touch_pan.h nexus::TouchPan):  *)
(* the events the window takes in place of a finger's, as Prax's UIKit     *)
(* backend makes them on iOS.                                              *)
(*                                                                         *)
(* A touch comes down (Track). Moved past the slop, its pointer is         *)
(* cancelled and it pans: Scroll Begin, then a Change for each move        *)
(* (Pan). Lifted, the pan ends (End), and a lift at speed coasts on with   *)
(* Momentum each frame until it ends (Coast, End). A finger that comes     *)
(* down on a coast stops it (End) and is no press: its events are taken    *)
(* until it lifts (caught). A tap, a mouse, a pen, a second finger, a key  *)
(* and a drag where the window says a finger does not pan pass as they     *)
(* came.                                                                   *)
(*                                                                         *)
(* The state is TouchPan's: its phase, caught_, and pointer_ while it     *)
(* holds one. `out` is what the last step gave the window, by kind:        *)
(*   "pass"      the event as it came                                     *)
(*   "cancel"    a PointerCancel the pan made, its finger's press undone  *)
(*   "begin", "change", "end", "momentum"   Scroll events, by phase        *)
(* `was` is the state before the last step and `act` the event it took,   *)
(* so that the invariants speak of steps. The coast's speed and distance  *)
(* are numbers the unit test checks (tests/android/touch_pan_unit.cpp     *)
(* flickCoasts); here a lift in a pan may or may not coast, and a frame of *)
(* a coast may or may not end it, as the code's speed decides.             *)
(*                                                                         *)
(* TouchPanTrace.tla checks that the code's traces (tests/model/           *)
(* touch_pan_walk.cpp) are behaviours of this spec.                        *)
(***************************************************************************)
EXTENDS Integers, Sequences

CONSTANTS
    Fingers,    \* the pointer ids of touches
    Others      \* the pointer ids of mice and pens

\* No pointer: pointer ids are positive here (the walk's and the model checks').
None == 0
Pointers == Fingers \cup Others
ASSUME None \notin Pointers
PointerKinds == {"down", "move", "up", "cancel"}
Phases == {"Idle", "Track", "Pan", "Coast"}
Kinds == {"pass", "cancel", "begin", "change", "end", "momentum"}
\* The ways a pan can be built wrong, for the reversed witnesses (witnesses/WTouchPan*.tla); "none" is TouchPan.
Faults == {"none", "no-cancel", "caught-leaks"}

VARIABLES phase, caught, owner, out, was, act
vars == <<phase, caught, owner, out, was, act>>

Holding == phase \in {"Track", "Pan"} \/ caught
Ours(p) == Holding /\ p = owner

Remember(k, p) ==
    /\ was' = [phase |-> phase, caught |-> caught, owner |-> owner]
    /\ act' = [kind |-> k, p |-> p, touch |-> p \in Fingers]

Init ==
    /\ phase = "Idle"
    /\ caught = FALSE
    /\ owner = None
    /\ out = <<>>
    /\ was = [phase |-> "Idle", caught |-> FALSE, owner |-> None]
    /\ act = [kind |-> "init", p |-> None, touch |-> FALSE]

\* A pointer's event of kind k from pointer p, while a finger's drag pans or not (pans), past the slop from where the
\* tracked finger came down or not (far), and moved from where it last was or not (moved).
PointerWith(fault, k, p, pans, far, moved) ==
    /\ Remember(k, p)
    /\ IF caught /\ Ours(p) THEN
           \* The finger that stopped a coast: taken until it lifts.
           /\ caught' = (k \notin {"up", "cancel"})
           /\ out' = IF fault = "caught-leaks" /\ k = "up" THEN <<"pass">> ELSE <<>>
           /\ UNCHANGED <<phase, owner>>
       ELSE IF k = "down" /\ p \in Fingers THEN
           IF phase = "Coast" THEN
               \* A finger on a coast stops it, and is no press.
               /\ phase' = "Idle"
               /\ caught' = TRUE
               /\ owner' = p
               /\ out' = <<"end">>
           ELSE IF phase = "Idle" /\ ~caught /\ pans THEN
               /\ phase' = "Track"
               /\ owner' = p
               /\ out' = <<"pass">>
               /\ UNCHANGED caught
           ELSE
               /\ out' = <<"pass">>
               /\ UNCHANGED <<phase, caught, owner>>
       ELSE IF ~Ours(p) THEN
           /\ out' = <<"pass">>
           /\ UNCHANGED <<phase, caught, owner>>
       ELSE IF phase = "Track" THEN
           IF k = "move" /\ far THEN
               \* Past the slop: the press is cancelled, and the drag pans from here.
               /\ phase' = "Pan"
               /\ out' = IF fault = "no-cancel" THEN <<"begin", "change">> ELSE <<"cancel", "begin", "change">>
               /\ UNCHANGED <<caught, owner>>
           ELSE
               /\ phase' = IF k \in {"up", "cancel"} THEN "Idle" ELSE "Track"
               /\ out' = <<"pass">>
               /\ UNCHANGED <<caught, owner>>
       ELSE
           \* Pan: a move scrolls under the finger; anything else ends the drag, and a lift at speed coasts on.
           IF k = "move" THEN
               /\ out' = IF moved THEN <<"change">> ELSE <<>>
               /\ UNCHANGED <<phase, caught, owner>>
           ELSE
               /\ out' = <<"end">>
               /\ phase' \in (IF k = "up" THEN {"Coast", "Idle"} ELSE {"Idle"})
               /\ UNCHANGED <<caught, owner>>

\* A frame: a coast moves on (Momentum, when it has gone a whole step), or comes to rest (the rest of its way, then End).
Frame ==
    /\ Remember("frame", None)
    /\ IF phase = "Coast" THEN
           \/ /\ out' \in {<<"momentum">>, <<>>}
              /\ UNCHANGED <<phase, caught, owner>>
           \/ /\ phase' = "Idle"
              /\ out' \in {<<"momentum", "end">>, <<"end">>}
              /\ UNCHANGED <<caught, owner>>
       ELSE
           /\ out' = <<>>
           /\ UNCHANGED <<phase, caught, owner>>

\* The frame that ends a coast, for its fairness: a coast slows to rest.
CoastEnds == Frame /\ phase = "Coast" /\ phase' = "Idle"

\* Anything but a pointer (a key, a scroll, text) passes.
Key ==
    /\ Remember("key", None)
    /\ out' = <<"pass">>
    /\ UNCHANGED <<phase, caught, owner>>

NextWith(fault) ==
    \/ \E k \in PointerKinds, p \in Pointers, pans, far, moved \in BOOLEAN : PointerWith(fault, k, p, pans, far, moved)
    \/ Frame
    \/ Key

Next == NextWith("none")

Spec == Init /\ [][Next]_vars /\ SF_vars(CoastEnds)

-----------------------------------------------------------------------------
TypeOK ==
    /\ phase \in Phases
    /\ caught \in BOOLEAN
    /\ owner \in Pointers \cup {None}
    /\ out \in Seq(Kinds)
    /\ Len(out) <= 3

Has(kind) == \E i \in 1..Len(out) : out[i] = kind

\* A finger that stopped a coast holds nothing else up: nothing tracks or pans or coasts while it is down.
CaughtIdle == caught => phase = "Idle"
\* Only a touch tracks or pans.
OnlyFingersPan == phase \in {"Track", "Pan"} => owner \in Fingers
\* A pan begins only from a tracked finger, its press cancelled first: the window never sees a press and a pan of
\* the same finger at once (a drag over the transcript scrolls it and selects nothing).
CancelBeforeBegin == \A i \in 1..Len(out) : out[i] = "begin" => i > 1 /\ out[i - 1] = "cancel" /\ was.phase = "Track"
\* The pan makes a cancel only as it begins.
CancelOnlyToPan == Has("cancel") => was.phase = "Track" /\ phase = "Pan" /\ Has("begin")
\* Scroll changes only while a drag pans; momentum only while a coast runs; an end only closes a pan or a coast.
ChangeWhilePanning == Has("change") => phase = "Pan"
MomentumWhileCoasting == Has("momentum") => was.phase = "Coast"
EndClosesAScroll == Has("end") => was.phase \in {"Pan", "Coast"} /\ phase \in {"Idle", "Coast"}
\* A touch on a coast stops it, and its press goes nowhere.
CatchStopsCoast == (act.kind = "down" /\ act.touch /\ was.phase = "Coast") => out = <<"end">> /\ caught /\ phase = "Idle"
\* The caught finger's events, its lift above all, reach no one: no tap where a coast was stopped.
CaughtTakesItsFinger == (was.caught /\ act.kind \in PointerKinds /\ act.p = was.owner) => out = <<>>
\* A mouse or a pen never starts a pan: its drag selects, as before.
OthersPass == (act.kind \in PointerKinds /\ ~act.touch /\ ~(was.caught /\ act.p = was.owner) /\
               ~(was.phase \in {"Track", "Pan"} /\ act.p = was.owner)) => out = <<"pass">>

\* A coast comes to rest.
Settles == phase = "Coast" ~> phase = "Idle"
=============================================================================
