------------------------ MODULE AppFramePiecesTrace ------------------------
(* The real FramePieces (app/sync/tests/frame_pieces_walk.cpp) step by step: each record's state, read off the object
   and its link after the step, is what AppFramePieces.tla's function gives for that step from the record before. *)
EXTENDS Naturals, Sequences, TLC, AppFramePiecesTraceData

Queue == 2
VARIABLES s, links, cursor, stepValid
M == INSTANCE AppFramePieces WITH N <- 1000000, MaxLinks <- 1000000, Bug <- "none"

StateOf(r) == [next |-> r.next, room |-> r.room, out |-> r.out, rest |-> r.rest]
After(st, r) ==
    CASE r.op = "send" -> M!SendTo(st)
      [] r.op = "flush" -> M!FlushTo(st)
      [] r.op = "drain" -> M!DrainTo(st, r.n)
      [] r.op = "newlink" -> M!NewLinkTo(st)
Valid(c) == StateOf(Trace[c]) = After(StateOf(Trace[c - 1]), Trace[c]) /\ M!StreamOf(StateOf(Trace[c]))

Init == cursor = 1 /\ stepValid = (StateOf(Trace[1]) = M!Start) /\ s = 0 /\ links = 0
TraceNext ==
    /\ UNCHANGED <<s, links>>
    /\ IF cursor < Len(Trace)
       THEN cursor' = cursor + 1 /\ stepValid' = (stepValid /\ Valid(cursor'))
       ELSE UNCHANGED <<cursor, stepValid>>
TraceSpec == Init /\ [][TraceNext]_<<s, links, cursor, stepValid>>
Matches == stepValid
=============================================================================
