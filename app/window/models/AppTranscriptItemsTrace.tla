---------------------- MODULE AppTranscriptItemsTrace ----------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real TranscriptItems *)
(* (app/window/transcript_items.h) is a behaviour of AppTranscriptItems.   *)
(* app/window/tests/transcript_items_walk.cpp drives it with a seeded      *)
(* random walk and writes AppTranscriptItemsTraceData.tla beside this      *)
(* module: TraceHide, and Trace, one record a step, with the step and the  *)
(* items, the places held and the places declared after it. Each step pins *)
(* the spec's next state to the record; one the spec cannot take to that   *)
(* state has no successor, which TLC reports as a deadlock.                *)
(***************************************************************************)
EXTENDS Integers, Sequences, AppTranscriptItemsTraceData

VARIABLES log, items, held, declared, names, l

M == INSTANCE AppTranscriptItems WITH MaxEntries <- 1000, Hide <- TraceHide, Fault <- "none"

ASSUME Len(Trace) >= 1

TraceInit == M!Init /\ l = 1

TraceNext ==
    \/ /\ l <= Len(Trace)
       /\ l' = l + 1
       /\ LET s == Trace[l]
          IN /\ items' = s.items /\ held' = s.held /\ declared' = s.declared
             /\ CASE s.op = "arrive" -> M!Arrive(s.kind)
                  [] s.op = "clear" -> M!Clear
                  [] s.op = "regroup" -> \E back \in SUBSET (0..Len(log)) : M!Regroup(s.kind, s.at, back)
                                             \* One whose pieces were laid out is not left uncut.
                                             /\ \A i \in 1..Len(s.items) :
                                                  s.items[i].pieces = 0 => s.items[i].first \notin s.measured
                  [] s.op = "mirror" -> \E cuts \in SUBSET M!UncutPlaces :
                                            /\ M!Mirror(cuts) \/ (cuts = {} /\ UNCHANGED <<log, items, held, declared, names>>)
                                            \* One that is cut in the other mode is not left uncut.
                                            /\ \A i \in 1..Len(s.items) :
                                                 s.items[i].pieces = 0 => s.items[i].first \notin s.measured
                  [] s.op = "look" -> \E cuts \in SUBSET M!UncutPlaces : M!Look(cuts, s.first, s.end, s.next)
    \/ l > Len(Trace) /\ UNCHANGED <<log, items, held, declared, names, l>>

TraceSpec == TraceInit /\ [][TraceNext]_<<log, items, held, declared, names, l>>

TypeOK == M!TypeOK
Ordered == M!Ordered
Covered == M!Covered
NoStack == M!NoStack
PiecesWhole == M!PiecesWhole
Gaps == M!Gaps
HeldNames == M!HeldNames
=============================================================================
