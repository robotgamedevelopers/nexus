------------------------- MODULE EmbedOutboxTrace -------------------------
(* Trace validation: binds EmbedOutbox.tla, through INSTANCE with Fault = "none",
   to a seeded run of the real nexus::embed::Outbox (tests/outbox_walk.cpp). Each
   record is one call the walk made and what the code then showed; each step must
   be a step of the model, and the code's counters must equal the model's. *)
EXTENDS Naturals, Sequences, EmbedOutboxTraceData

CONSTANTS Cap, MaxPosts, MaxFrame, MaxPollCap

VARIABLES head, tail, ring, lastSeq, frame, closed, polledSeq, polledFrame, inOrder, postedAfterClose, cursor

M == INSTANCE EmbedOutbox WITH Fault <- "none"

traceVars == <<cursor, head, tail, ring, lastSeq, frame, closed, polledSeq, polledFrame, inOrder, postedAfterClose>>

TraceStep(r) ==
    CASE r.op = "frame"         -> M!NoteFrame(r.arg)
      [] r.op = "frame_refused" -> M!FrameRefused(r.arg)
      [] r.op = "post"          -> M!Post
      [] r.op = "post_refused"  -> M!PostRefused
      [] r.op = "poll"          -> M!Poll(r.arg)
      [] r.op = "poll_empty"    -> M!PollEmpty
      [] r.op = "close"         -> M!Close
      [] OTHER                  -> FALSE

TraceInit == M!Init /\ cursor = 1
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ TraceStep(Trace[cursor'])
    ELSE UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext]_traceVars

Matches ==
    LET r == Trace[cursor] IN
        /\ r.head = head
        /\ r.tail = tail
        /\ r.lastSeq = lastSeq
        /\ r.frame = frame
        /\ r.closed = closed
        /\ r.polledSeq = polledSeq

TraceBounded == M!Bounded
TraceInOrder == M!InOrder
TraceNothingLost == M!NothingLost
TraceNoPostAfterClose == M!NoPostAfterClose
=============================================================================
