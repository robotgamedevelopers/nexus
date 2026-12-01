---------------------------- MODULE ScannerExtent ----------------------------
(***************************************************************************)
(* The scanner's range (src/scanner_glow.h nexus::ScannerExtent and        *)
(* ScannerSweep::head, drawn by src/view.cpp): the lamps the working        *)
(* scanner's head crosses as agents come and go. Glenn, 2026-11-30: "the   *)
(* knight rider then stops at the second last blip before returning left.  *)
(* No. It must expand as the blips expand!!! smoothly ideally."             *)
(*                                                                         *)
(* Time is frames. Each frame the count of lamps is read; the extent (the  *)
(* lamps the head crosses, in Unit-ths of a lamp) glides toward it, at     *)
(* most MaxStep a frame, and reaches it within Glide frames of the last    *)
(* change (the code: half a cosine over kScannerExtentSeconds). The head   *)
(* (Unit-ths of a lamp from the first) is anywhere in the extent, at its    *)
(* far end at the cycle's frame Turn and on the first lamp at frame 0      *)
(* (the code: (extent - 1) * curve(phase), the curve 1 at half a cycle and *)
(* 0 at its start, whatever its rest at each end).                         *)
(*                                                                         *)
(*   count   the lamps there are (agents working)                          *)
(*   ext     the extent, Unit per lamp                                     *)
(*   head    the head's place, Unit per lamp, 0 the first lamp             *)
(*   frame   the frame of the cycle                                        *)
(*   since   frames since the count last changed, up to Glide              *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS MaxLamps, Unit, Cycle, Turn, Glide, MaxStep

ASSUME /\ MaxLamps >= 2 /\ Unit >= 1 /\ Turn \in 1..(Cycle - 1) /\ Glide >= 1
       /\ MaxStep * Glide >= (MaxLamps - 1) * Unit

VARIABLES count, ext, head, frame, since

vars == <<count, ext, head, frame, since>>

Abs(x) == IF x < 0 THEN -x ELSE x
Min(a, b) == IF a < b THEN a ELSE b

Target == count * Unit

TypeOK ==
    /\ count \in 1..MaxLamps
    /\ ext \in Unit..(MaxLamps * Unit)
    /\ head \in 0..((MaxLamps - 1) * Unit)
    /\ frame \in 0..(Cycle - 1)
    /\ since \in 0..Glide

Init ==
    /\ count \in 1..MaxLamps
    /\ ext = count * Unit
    /\ head = 0
    /\ frame = 0
    /\ since = Glide

\* An agent starts or ends (the count read at a frame): the lamp comes or goes whole, and nothing else moves.
Change(n) ==
    /\ n \in 1..MaxLamps
    /\ n # count
    /\ count' = n
    /\ since' = 0
    /\ UNCHANGED <<ext, head, frame>>

\* The extent's frame: toward the count, at most MaxStep, and close enough to reach it by the glide's end.
Glides(e, s) ==
    /\ e \in Unit..(MaxLamps * Unit)
    /\ Abs(e - ext) <= MaxStep
    /\ (ext <= Target => ext <= e /\ e <= Target)
    /\ (ext >= Target => Target <= e /\ e <= ext)
    /\ Abs(Target - e) <= MaxStep * (Glide - s)

\* The head's place in a frame, given the extent then.
Places(h, e, f) ==
    /\ h \in 0..(e - Unit)
    /\ (f = Turn => h = e - Unit)
    /\ (f = 0 => h = 0)

\* The next frame, the extent then e and the head h.
TickToWith(G(_, _), e, h) ==
    /\ frame' = (frame + 1) % Cycle
    /\ since' = Min(since + 1, Glide)
    /\ G(e, since')
    /\ Places(h, e, frame')
    /\ ext' = e
    /\ head' = h
    /\ UNCHANGED count

TickWith(G(_, _)) ==
    \E e \in Unit..(MaxLamps * Unit), h \in 0..((MaxLamps - 1) * Unit) : TickToWith(G, e, h)

TickTo(e, h) == TickToWith(Glides, e, h)

Tick == TickWith(Glides)

Next == Tick \/ \E n \in 1..MaxLamps : Change(n)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties *)

\* The head stays within the lamps it crosses.
HeadInRange == head <= ext - Unit

\* The bug's rule: once the extent has caught up, the head turns only at the last lamp there is, never one short.
TurnsAtLastLamp == (frame = Turn /\ since = Glide) => head = (count - 1) * Unit

\* A lamp coming or going moves neither the head, the extent nor the sweep's time: nothing jumps.
ChangeMovesNothing == [][count' # count => UNCHANGED <<ext, head, frame>>]_vars

\* The extent never steps further than MaxStep a frame.
ExtentSmooth == [][Abs(ext' - ext) <= MaxStep]_vars

=============================================================================
