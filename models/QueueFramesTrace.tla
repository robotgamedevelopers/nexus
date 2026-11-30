-------------------------- MODULE QueueFramesTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real pacer           *)
(* (src/sync/pacer.h), with Sessions' diffs of format 7 (queueRun) and the *)
(* window's apply, is a behaviour of QueueFrames.tla.                      *)
(*                                                                         *)
(* tests/sync/queue_frames_walk.cpp drives the code through a copy of      *)
(* mosh's bookkeeping (tests/sync/fake_mosh.h) with a seeded random walk:  *)
(* prompts queued and taken, the pacer's step sent as a diff from a state  *)
(* the sender holds, diffs lost, stale, or arriving, acknowledgements, and *)
(* the link made again. It writes QueueFramesTraceData.tla beside this     *)
(* module, which defines the instance (TracePrompts, TraceFrame,           *)
(* TraceMaxTakes, TraceMaxLinks, TraceMaxLoss, TraceMaxFlight) and Trace:  *)
(* one record per step, the state after it, read from the code: the        *)
(* server's queue, the states the pacer holds as mosh's sender's (with     *)
(* mosh's numbers), the diffs on the wire with the prompts each carries    *)
(* (read back from the diff's own bytes), and the newest state the         *)
(* window's receiver holds. A prompt is one unit: each is the same size,   *)
(* and the pacer's frame holds TraceFrame of them and no more.             *)
(*                                                                         *)
(* Each record after the first must be one step of QueueFrames' Next from  *)
(* the one before. Every safety property of QueueFrames is checked on the  *)
(* trace, and the walk ends with the window holding the server's queue.    *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets, TLC, QueueFramesTraceData

VARIABLES q, made, taken, sent, flight, rnum, rq, links, lost, l

Q == INSTANCE QueueFrames WITH Prompts <- TracePrompts, Frame <- TraceFrame, MaxTakes <- TraceMaxTakes,
                               MaxLinks <- TraceMaxLinks, MaxLoss <- TraceMaxLoss, MaxFlight <- TraceMaxFlight

traceVars == <<q, made, taken, sent, flight, rnum, rq, links, lost, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ q = s.q
    /\ made = s.made
    /\ taken = s.taken
    /\ sent = s.sent
    /\ flight = s.flight
    /\ rnum = s.rnum
    /\ rq = s.rq
    /\ links = s.links
    /\ lost = s.lost

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ q' = s.q
    /\ made' = s.made
    /\ taken' = s.taken
    /\ sent' = s.sent
    /\ flight' = s.flight
    /\ rnum' = s.rnum
    /\ rq' = s.rq
    /\ links' = s.links
    /\ lost' = s.lost

TraceInit == l = 1 /\ Q!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Q!Next
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
FrameFits == Q!FrameFits
InOrder == Q!InOrder
NothingInvented == Q!NothingInvented
\* The walk ends settled: the window holds the server's queue.
EndsWhole == l = Len(Trace) => rq = q

=============================================================================
