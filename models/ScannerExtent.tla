---------------------------- MODULE ScannerExtent ----------------------------
(***************************************************************************)
(* The scanner's pips and range (src/scanner_glow.h nexus::ScannerPips,    *)
(* ScannerExtent and ScannerSweep::head, drawn by src/view.cpp): the pips  *)
(* the working scanner shows as agents come and go, and the lamps its head *)
(* crosses. Glenn, 2026-11-30: "the knight rider then stops at the second  *)
(* last blip before returning left. No. It must expand as the blips        *)
(* expand!!! smoothly ideally." and "every few second she creates extra    *)
(* pips briefly and deletes them again within 0.25 secs."                  *)
(*                                                                         *)
(* Time is frames. Each frame the agents are seen (raw); a pip shows once  *)
(* its agent has lasted Hold frames, and goes as soon as it does (the      *)
(* code: the least count seen over kScannerPipSeconds). The extent (the    *)
(* lamps the head crosses, in Unit-ths of a lamp) glides toward the pips   *)
(* shown, at most MaxStep a frame, and reaches them within Glide frames of *)
(* the last change (the code: half a cosine over kScannerExtentSeconds).   *)
(* The head (Unit-ths of a lamp from the first) is anywhere in the extent, *)
(* at its far end at the cycle's frame Turn and on the first lamp at frame *)
(* 0 (the code: (extent - 1) * curve(phase), the curve 1 at half a cycle   *)
(* and 0 at its start, whatever its rest at each end).                     *)
(*                                                                         *)
(*   raw     the agents seen                                               *)
(*   above   for each k, the frames the agents seen have been at least k,  *)
(*           up to Hold                                                    *)
(*   count   the pips shown                                                *)
(*   ext     the extent, Unit per lamp                                     *)
(*   head    the head's place, Unit per lamp, 0 the first lamp             *)
(*   frame   the frame of the cycle                                        *)
(*   since   frames since the pips shown last changed, up to Glide         *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS MaxLamps, Unit, Cycle, Turn, Glide, MaxStep, Hold

ASSUME /\ MaxLamps >= 2 /\ Unit >= 1 /\ Turn \in 1..(Cycle - 1) /\ Glide >= 1 /\ Hold >= 1
       /\ MaxStep * Glide >= (MaxLamps - 1) * Unit

VARIABLES raw, above, count, ext, head, frame, since

vars == <<raw, above, count, ext, head, frame, since>>

Lamps == 1..MaxLamps
Abs(x) == IF x < 0 THEN -x ELSE x
Min(a, b) == IF a < b THEN a ELSE b

Target == count * Unit

\* The pips the agents seen have earned: the most that have all lasted Hold frames.
Earned == CHOOSE k \in 1..raw : above[k] >= Hold /\ \A j \in (k + 1)..raw : above[j] < Hold

TypeOK ==
    /\ raw \in Lamps
    /\ above \in [Lamps -> 0..Hold]
    /\ count \in Lamps
    /\ ext \in Unit..(MaxLamps * Unit)
    /\ head \in 0..((MaxLamps - 1) * Unit)
    /\ frame \in 0..(Cycle - 1)
    /\ since \in 0..Glide

Init ==
    /\ raw \in Lamps
    /\ above = [k \in Lamps |-> IF k <= raw THEN Hold ELSE 0]
    /\ count = raw
    /\ ext = count * Unit
    /\ head = 0
    /\ frame = 0
    /\ since = Glide

\* The agents seen change to n, at a frame: a pip whose agent went goes at once, whole; one that came waits.
See(n) ==
    /\ n \in Lamps
    /\ n # raw
    /\ raw' = n
    /\ above' = [k \in Lamps |-> IF k <= Min(raw, n) THEN above[k] ELSE 0]
    /\ IF n < count THEN count' = n /\ since' = 0 ELSE UNCHANGED <<count, since>>
    /\ UNCHANGED <<ext, head, frame>>

\* The pips that have lasted show, whole: nothing else moves.
Show ==
    /\ Earned > count
    /\ count' = Earned
    /\ since' = 0
    /\ UNCHANGED <<raw, above, ext, head, frame>>

\* The extent's frame: toward the pips shown, at most MaxStep, and close enough to reach them by the glide's end.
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
    /\ above' = [k \in Lamps |-> IF k <= raw THEN Min(above[k] + 1, Hold) ELSE 0]
    /\ G(e, since')
    /\ Places(h, e, frame')
    /\ ext' = e
    /\ head' = h
    /\ UNCHANGED <<raw, count>>

TickWith(G(_, _)) ==
    \E e \in Unit..(MaxLamps * Unit), h \in 0..((MaxLamps - 1) * Unit) : TickToWith(G, e, h)

TickTo(e, h) == TickToWith(Glides, e, h)

Tick == TickWith(Glides)

Next == Tick \/ Show \/ \E n \in Lamps : See(n)

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
(* Properties *)

\* The head stays within the lamps it crosses.
HeadInRange == head <= ext - Unit

\* The bug's rule: once the extent has caught up, the head turns only at the last pip shown, never one short.
TurnsAtLastLamp == (frame = Turn /\ since = Glide) => head = (count - 1) * Unit

\* Every pip shown is an agent there, which has lasted Hold frames: a blip shorter than that never shows.
PipsLasted == count <= raw /\ \A k \in 1..count : above[k] >= Hold

\* A pip coming or going moves neither the head, the extent nor the sweep's time: nothing jumps.
ChangeMovesNothing == [][count' # count => UNCHANGED <<ext, head, frame>>]_vars

\* The extent never steps further than MaxStep a frame.
ExtentSmooth == [][Abs(ext' - ext) <= MaxStep]_vars

=============================================================================
