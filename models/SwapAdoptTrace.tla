--------------------------- MODULE SwapAdoptTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real drivers' side   *)
(* of the swap (src/server/drivers.h swappable, swapSessions, adopt) is a  *)
(* behaviour of SwapAdopt.tla.                                             *)
(*                                                                         *)
(* tests/server/swap_adopt_walk drives Drivers over the in-memory rig      *)
(* (tests/server/drivers_swap_rig.h) with a seeded random walk over two    *)
(* sessions: prompts, archives, an ending driver's exit, and swaps taken   *)
(* at the drivers' own swap points, adopted, refused, or gone back. It     *)
(* writes SwapAdoptTraceData.tla beside this module: one record per step,  *)
(* the state after it. Each record after the first must be one step of     *)
(* SwapAdopt's Next from the one before, or no change at all (a deadlock   *)
(* otherwise).                                                             *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, SwapAdoptTraceData

CONSTANTS Sessions, Bug

VARIABLES open, slot, proc, img, record, bad, orphan, cut, spoiled, stranded, l

S == INSTANCE SwapAdopt

specVars == <<open, slot, proc, img, record, bad, orphan, cut, spoiled, stranded>>
traceVars == <<open, slot, proc, img, record, bad, orphan, cut, spoiled, stranded, l>>

Is(k) ==
    LET r == Trace[k] IN
    /\ open = r.open /\ slot = r.slot /\ proc = r.proc /\ img = r.img /\ record = r.record /\ bad = r.bad
    /\ orphan = r.orphan /\ cut = r.cut /\ spoiled = r.spoiled /\ stranded = r.stranded

Becomes(k) ==
    LET r == Trace[k] IN
    /\ open' = r.open /\ slot' = r.slot /\ proc' = r.proc /\ img' = r.img /\ record' = r.record /\ bad' = r.bad
    /\ orphan' = r.orphan /\ cut' = r.cut /\ spoiled' = r.spoiled /\ stranded' = r.stranded

TraceMatches == Is(l)

TraceInit == l = 1 /\ S!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ S!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
RecordHeld == S!RecordHeld
SwapKeepsAdoptable == S!SwapKeepsAdoptable
NoOrphan == S!NoOrphan
NoStranded == S!NoStranded

=============================================================================
