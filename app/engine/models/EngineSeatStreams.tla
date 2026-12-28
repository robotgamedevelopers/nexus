------------------------------ MODULE EngineSeatStreams ------------------------------
\* The connections of one seat MCP endpoint (app/engine/seat_streams.{h,cpp}, row 1.3), at a tiny size and with the
\* code's own layout: each connection's read buffer with its consumed offset and the start of its unfinished line,
\* the skip to the newline of a request passed over and the head kept of it, the send buffer with its offset, both
\* compacted as the code compacts them, the endpoint's held bytes against its budget (backpressure), the stopped-
\* reader clock, the peer's two pipes, and the calls still running at the end of a stream (v1's answer_each).
\*
\* Every operator below mirrors the C++ function of the same name; a byte is "x" or "n" (the newline). The trace walk
\* (app/tests/engine_seat_streams_walk.cpp, EngineSeatStreamsTrace.tla) binds it to the real SeatStreams.
\*
\* Fault (reversed witnesses, each refused):
\*   "no_skip"          an unfinished line past the limit closes the connection (the fault #2185's read found)
\*   "budget_deadlock"  at the budget no connection is read, an unfinished request included
\*   "no_stall_close"   a peer that stopped reading is never closed
\*   "off_by_one"       a line of exactly the limit is taken as past it (a read-boundary off by one)
\*   "eof_cancels"      the end of a stream closes the connection with calls still running
\*   "no_eof_ceiling"   a peer that has gone is waited for forever (a call with no deadline holds it: liveness)
\*   "half_closed_cut"  a peer that only ended its own stream, and still reads, is cut off with a call running
\*   "large_cut"        an answer larger than ConnTxCap less what is unsent is replaced, however little is queued
\*   "no_at_budget_stop" at the budget, a connection that is behind is still read and its requests still run, so the
\*                      small answers and error lines that pass the bounds grow without limit (HeldBounded)
\*   "call_uncounted"   an open call counts its answer's room and not its request, which the engine keeps: a seat may
\*                      then have far more held for it than the budget (HeldBounded)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Conns, LineLimit, HeadBytes, StopReadTx, ConnTxCap, Budget, ReadChunk, CompactAt, StallLimit,
          KernelCap, MaxWrites, AnswerSizes, AlwaysQueued, OwedSize, AtBudgetStop, EofWaitLimit, Bytes, Fault

VARIABLES st,         \* st[c]: the connection's buffers (SeatStream), plus two ghosts (skipTotal, wrong)
          inq,        \* bytes the peer wrote that the server has not read (its pipe, at most KernelCap)
          written,    \* bytes the peer has written in all
          shut,       \* the peer ended its stream (it may still read)
          gone,       \* the peer closed the connection altogether (after ending its stream)
          outk,       \* answer bytes in the pipe to the peer (at most KernelCap)
          peerReads,  \* whether this peer reads its answers at all
          calls,      \* the lengths of this connection's requests whose answers come later, oldest first
          cancelledAtEof  \* ghost: a connection closed at the end of its stream with calls running

vars == <<st, inq, written, shut, gone, outk, peerReads, calls, cancelledAtEof>>

Sym == {"x", "r", "n"}   \* "r" is a carriage return: counted in a line's length, dropped before its newline
ASSUME Bytes \subseteq Sym  \* the bytes peers write (a witness may leave out "r" to stay small)
Errs == {"no", "peer", "stalled", "abandoned", "too_long"}
Min(a, b) == IF a <= b THEN a ELSE b
Max(a, b) == IF a >= b THEN a ELSE b

Fresh == [rx |-> <<>>, off |-> 0, pf |-> 0, skip |-> FALSE, over |-> FALSE, head |-> <<>>,
          tlen |-> 0, toff |-> 0, tfirst |-> 0, tnext |-> <<>>, stall |-> 0, taken |-> 0, eofWait |-> 0, eof |-> FALSE, err |-> "no", open |-> TRUE,
          skipTotal |-> 0, wrong |-> FALSE, cut |-> FALSE]

PendRx(s) == Len(s.rx) - s.off
PendTx(s) == s.tlen - s.toff
RECURSIVE SumSeq(_)
SumSeq(q) == IF Len(q) = 0 THEN 0 ELSE Head(q) + SumSeq(Tail(q))
\* What the open calls q hold: their requests, and room for each one's answer. CallsCounted is what the code counts.
CallsHeld(q) == SumSeq(q) + Len(q) * AlwaysQueued
CallsCounted(q) == IF Fault = "call_uncounted" THEN Len(q) * AlwaysQueued ELSE CallsHeld(q)
\* What a connection holds: unread requests, unsent answers, the kept head, and its open calls (k of it).
HeldRec(s, k) == IF s.open THEN PendRx(s) + PendTx(s) + Len(s.head) + k ELSE 0
\* Unsent bytes behind the answer now being sent, which ends at tfirst; tnext holds the lengths of those behind it
\* (the code finds them at their newlines).
Backlog(s) == IF PendTx(s) = 0 THEN 0 ELSE s.tlen - s.tfirst
MidLine(s) == s.skip \/ Len(s.rx) > s.pf
LinesReady(s) == s.pf > s.off

RECURSIVE SumHeld(_)
SumHeld(S) == IF S = {} THEN 0 ELSE LET x == CHOOSE x \in S : TRUE IN HeldRec(st[x], CallsCounted(calls[x])) + SumHeld(S \ {x})
HeldAll == SumHeld(Conns)
\* What is really kept for the peers, whatever the code counts.
RECURSIVE SumKept(_)
SumKept(S) == IF S = {} THEN 0 ELSE LET x == CHOOSE x \in S : TRUE IN HeldRec(st[x], CallsHeld(calls[x])) + SumKept(S \ {x})
RECURSIVE SumUnsent(_)
SumUnsent(S) == IF S = {} THEN 0
                ELSE LET x == CHOOSE x \in S : TRUE IN (IF st[x].open THEN PendTx(st[x]) ELSE 0) + SumUnsent(S \ {x})
UnsentAll == SumUnsent(Conns)

\* What a connection owes beyond its unread requests: unsent answers and its open calls.
Owed(c) == PendTx(st[c]) + CallsCounted(calls[c])

FirstN(b) == IF \E i \in 1..Len(b) : b[i] = "n"
             THEN CHOOSE i \in 1..Len(b) : b[i] = "n" /\ \A j \in 1..(i - 1) : b[j] # "n"
             ELSE 0
LastN(b) == IF \E i \in 1..Len(b) : b[i] = "n"
            THEN CHOOSE i \in 1..Len(b) : b[i] = "n" /\ \A j \in (i + 1)..Len(b) : b[j] # "n"
            ELSE 0

\* compact_buffer on the read buffer (compact_rx): rx_off and partial_from move with the erased front.
CompactRx(s) ==
    IF s.off >= Len(s.rx) THEN [s EXCEPT !.rx = <<>>, !.off = 0, !.pf = 0]
    ELSE IF s.off >= CompactAt /\ 2 * s.off >= Len(s.rx) THEN [s EXCEPT !.rx = SubSeq(s.rx, s.off + 1, Len(s.rx)), !.pf = s.pf - s.off, !.off = 0]
    ELSE s
CompactTx(s) ==
    IF s.toff >= s.tlen THEN [s EXCEPT !.tlen = 0, !.toff = 0, !.tfirst = 0]
    ELSE IF s.toff >= CompactAt /\ 2 * s.toff >= s.tlen THEN [s EXCEPT !.tlen = s.tlen - s.toff, !.tfirst = s.tfirst - s.toff, !.toff = 0]
    ELSE s

\* An answer or error line of k bytes at the end of the send buffer: the one now being sent when nothing was unsent.
AppendTx(s, k) ==
    LET t == CompactTx(s) IN
    IF PendTx(s) = 0 THEN [t EXCEPT !.tlen = t.tlen + k, !.tfirst = t.tlen + k]
    ELSE [t EXCEPT !.tlen = t.tlen + k, !.tnext = Append(t.tnext, k)]
QueueOwed(s) == AppendTx(s, OwedSize)

\* After a send: the answer now being sent is the first one with bytes left.
RECURSIVE Advance(_)
Advance(s) == IF s.toff < s.tfirst \/ Len(s.tnext) = 0 THEN s
              ELSE Advance([s EXCEPT !.tfirst = s.tfirst + s.tnext[1], !.tnext = Tail(s.tnext)])

\* queue_answer: a payload of a bytes (no newline) needs a + 1. Never replaced for its own size: only behind
\* ConnTxCap bytes already queued after the answer now being sent. cut is a ghost: one was replaced with less there.
QueueAnswer(s, a) ==
    LET need == a + 1
        room == IF Fault = "large_cut" THEN need <= ConnTxCap - Min(PendTx(s), ConnTxCap) ELSE Backlog(s) < ConnTxCap
    IN IF need <= AlwaysQueued \/ room
       THEN AppendTx(s, need)
       ELSE [QueueOwed(s) EXCEPT !.cut = s.cut \/ Backlog(s) < ConnTxCap]

BeginSkip(s, over) ==
    LET len == Len(s.rx) - s.pf
    IN [s EXCEPT !.head = SubSeq(s.rx, s.pf + 1, s.pf + Min(len, HeadBytes)), !.rx = SubSeq(s.rx, 1, s.pf),
                 !.skip = TRUE, !.over = over, !.skipTotal = len]

FinishSkip(s) ==
    LET o == QueueOwed(s)
    IN [o EXCEPT !.skip = FALSE, !.over = FALSE, !.head = <<>>, !.skipTotal = 0,
                 !.wrong = o.wrong \/ (~s.over /\ s.skipTotal <= LineLimit)]

RECURSIVE Ingest(_, _)
Ingest(s, b) ==
    IF Len(b) = 0 THEN s
    ELSE IF s.skip
    THEN LET i == FirstN(b)
             upto == IF i = 0 THEN Len(b) ELSE i - 1
             s1 == IF Len(s.head) < HeadBytes
                   THEN [s EXCEPT !.head = s.head \o SubSeq(b, 1, Min(upto, HeadBytes - Len(s.head)))]
                   ELSE s
             s2 == [s1 EXCEPT !.skipTotal = s1.skipTotal + upto]
         IN IF i = 0 THEN s2 ELSE Ingest(FinishSkip(s2), SubSeq(b, i + 1, Len(b)))
    ELSE LET r == s.rx \o b
             ln == LastN(b)
             s1 == [s EXCEPT !.rx = r, !.pf = IF ln = 0 THEN s.pf ELSE Len(s.rx) + ln]
             partial == Len(r) - s1.pf
             tooLong == IF Fault = "off_by_one" THEN partial >= LineLimit ELSE partial > LineLimit
         IN IF ~tooLong THEN s1
            ELSE IF Fault = "no_skip" THEN [s1 EXCEPT !.err = "too_long"]
            ELSE BeginSkip(s1, FALSE)

WantsRead(c) ==
    LET s == st[c] IN
    /\ s.open /\ ~s.eof /\ s.err = "no"
    /\ PendTx(s) < StopReadTx
    /\ ~(~MidLine(s) /\ LinesReady(s) /\ PendRx(s) >= LineLimit)
    /\ IF Fault = "budget_deadlock" THEN HeldAll < Budget
       ELSE (HeldAll < Budget \/ (MidLine(s) /\ (Owed(c) <= AtBudgetStop \/ Fault = "no_at_budget_stop")))

CanDispatch(c) ==
    LET s == st[c] IN
    /\ s.open /\ s.err = "no" /\ PendTx(s) < StopReadTx /\ LinesReady(s)
    /\ \/ Fault = "no_at_budget_stop"
       \/ UnsentAll < Budget /\ ~(HeldAll >= Budget /\ Owed(c) > AtBudgetStop)
CanFlush(c) == LET s == st[c] IN s.open /\ s.err = "no" /\ PendTx(s) > 0 /\ (gone[c] \/ outk[c] < KernelCap)

Closable(c) ==
    LET s == st[c] IN
    \/ s.err # "no"
    \/ (s.eof /\ PendTx(s) = 0 /\ ~LinesReady(s) /\ (Len(calls[c]) = 0 \/ Fault = "eof_cancels"))

----------------------------------------------------------------------------------------------------------------
Init ==
    /\ st = [c \in Conns |-> Fresh]
    /\ inq = [c \in Conns |-> <<>>]
    /\ written = [c \in Conns |-> 0]
    /\ shut = [c \in Conns |-> FALSE]
    /\ gone = [c \in Conns |-> FALSE]
    /\ outk = [c \in Conns |-> 0]
    /\ peerReads \in [Conns -> BOOLEAN]
    /\ calls = [c \in Conns |-> <<>>]
    /\ cancelledAtEof = FALSE

PeerWrite(c, b) ==
    /\ st[c].open /\ ~shut[c] /\ written[c] < MaxWrites /\ Len(inq[c]) < KernelCap
    /\ inq' = [inq EXCEPT ![c] = Append(@, b)]
    /\ written' = [written EXCEPT ![c] = @ + 1]
    /\ UNCHANGED <<st, shut, outk, peerReads, calls, cancelledAtEof, gone>>

PeerShut(c) ==
    /\ st[c].open /\ ~shut[c]
    /\ shut' = [shut EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<st, inq, written, outk, peerReads, calls, cancelledAtEof, gone>>

\* A peer that closes at once ends its stream first.
PeerGone(c) ==
    /\ st[c].open /\ shut[c] /\ ~gone[c]
    /\ gone' = [gone EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<st, inq, written, shut, outk, peerReads, calls, cancelledAtEof>>

PeerRead(c) ==
    /\ st[c].open /\ ~gone[c] /\ peerReads[c] /\ outk[c] > 0
    /\ outk' = [outk EXCEPT ![c] = 0]
    /\ UNCHANGED <<st, inq, written, shut, peerReads, calls, cancelledAtEof, gone>>

\* flush: one send takes what the pipe has room for; to a peer that has gone it fails, and the connection is to be closed.
Flush(c) ==
    /\ CanFlush(c)
    /\ IF gone[c] THEN st' = [st EXCEPT ![c].err = "peer"] /\ UNCHANGED outk ELSE
       LET s == st[c]
           n == Min(PendTx(s), KernelCap - outk[c])
           t == CompactTx(Advance([s EXCEPT !.toff = s.toff + n]))
       IN /\ st' = [st EXCEPT ![c] = [t EXCEPT !.taken = s.taken + n]]
          /\ outk' = [outk EXCEPT ![c] = @ + n]
    /\ UNCHANGED <<inq, written, shut, peerReads, calls, cancelledAtEof, gone>>

\* read_once: recv of up to ReadChunk bytes, or the end of the stream once the pipe is empty and the peer shut it;
\* a connection not read now (behind, or at the budget) still sees the end of its stream (a peek).
AtEndOnly(c) == st[c].open /\ ~st[c].eof /\ st[c].err = "no" /\ Len(inq[c]) = 0 /\ shut[c]
Read(c) ==
    /\ (WantsRead(c) /\ (Len(inq[c]) > 0 \/ shut[c])) \/ (~WantsRead(c) /\ AtEndOnly(c))
    /\ LET s0 == CompactRx(st[c]) IN
       IF Len(inq[c]) > 0
       THEN LET k == Min(ReadChunk, Len(inq[c]))
                b == SubSeq(inq[c], 1, k)
                s1 == IF ~s0.skip /\ Len(s0.rx) > s0.pf /\ HeldAll >= Budget THEN BeginSkip(s0, TRUE) ELSE s0
            IN /\ st' = [st EXCEPT ![c] = Ingest(s1, b)]
               /\ inq' = [inq EXCEPT ![c] = SubSeq(@, k + 1, Len(@))]
       ELSE LET s1 == [s0 EXCEPT !.eof = TRUE]
                s2 == IF s1.skip THEN FinishSkip(s1)
                      ELSE IF Len(s1.rx) > s1.pf THEN [s1 EXCEPT !.rx = Append(s1.rx, "n"), !.pf = Len(s1.rx) + 1]
                      ELSE s1
            IN /\ st' = [st EXCEPT ![c] = s2]
               /\ UNCHANGED inq
    /\ UNCHANGED <<written, shut, outk, peerReads, calls, cancelledAtEof, gone>>

\* dispatch_one: the next complete line; a = 0 is a request whose answer comes later, else an answer of a bytes.
Dispatch(c, a) ==
    /\ CanDispatch(c)
    /\ LET s == st[c]
           i == FirstN(SubSeq(s.rx, s.off + 1, s.pf))
           len == i - 1                                       \* measured to the newline, a "r" before it included
           bare == IF len >= 1 /\ s.rx[s.off + len] = "r" THEN len - 1 ELSE len
           s1 == [s EXCEPT !.off = s.off + i]
           s2 == IF bare = 0 THEN QueueOwed(s1)   \* as v1: an empty line is answered -32700
                 ELSE IF len > LineLimit THEN QueueOwed(s1)
                 ELSE IF a = 0 THEN s1
                 ELSE QueueAnswer(s1, a)
       IN /\ st' = [st EXCEPT ![c] = CompactRx(s2)]
          /\ calls' = [calls EXCEPT ![c] = IF bare > 0 /\ len <= LineLimit /\ a = 0 THEN Append(@, bare) ELSE @]
    /\ UNCHANGED <<inq, written, shut, outk, peerReads, cancelledAtEof, gone>>

\* answer: a later answer, to the call at place j; dropped by a connection that is to be closed.
Complete(c, a, j) ==
    /\ st[c].open /\ j \in 1..Len(calls[c])
    /\ calls' = [calls EXCEPT ![c] = SubSeq(@, 1, j - 1) \o SubSeq(@, j + 1, Len(@))]
    /\ st' = IF st[c].err = "no" THEN [st EXCEPT ![c] = QueueAnswer(st[c], a)] ELSE st
    /\ UNCHANGED <<inq, written, shut, outk, peerReads, cancelledAtEof, gone>>

\* tick, one unit of loop time, after a flush that could send nothing: the stopped-reader clock, then the wait of an
\* connection whose peer has gone for its open calls.
Tick(c) ==
    LET s == st[c]
        s1 == IF PendTx(s) > 0 /\ s.taken = 0
              THEN [s EXCEPT !.stall = s.stall + 1, !.taken = 0,
                             !.err = IF s.stall + 1 >= StallLimit /\ Fault # "no_stall_close" THEN "stalled" ELSE "no"]
              ELSE [s EXCEPT !.stall = 0, !.taken = 0]
        waits == s.eof /\ Len(calls[c]) > 0 /\ (gone[c] \/ Fault = "half_closed_cut") /\ Fault # "no_eof_ceiling"   \* with the fault, no clock runs at all
        s2 == IF s1.err = "no" /\ waits
              THEN [s1 EXCEPT !.eofWait = s1.eofWait + 1,
                              !.err = IF s1.eofWait + 1 >= EofWaitLimit /\ Fault # "no_eof_ceiling"
                                      THEN "abandoned" ELSE "no"]
              ELSE s1
    IN
    /\ s.open /\ s.err = "no" /\ ~CanFlush(c)
    /\ (PendTx(s) > 0 /\ s.taken = 0) \/ s.stall > 0 \/ s.taken > 0 \/ waits
    /\ st' = [st EXCEPT ![c] = s2]
    /\ UNCHANGED <<inq, written, shut, outk, peerReads, calls, cancelledAtEof, gone>>

\* The owner closes it: calls still running on it are cancelled.
Close(c) ==
    /\ st[c].open /\ Closable(c)
    /\ st' = [st EXCEPT ![c].open = FALSE]
    /\ cancelledAtEof' = (cancelledAtEof \/ (st[c].err = "no" /\ Len(calls[c]) > 0))
    /\ calls' = [calls EXCEPT ![c] = <<>>]
    /\ UNCHANGED <<inq, written, shut, outk, peerReads, gone>>

Done == /\ \A c \in Conns : ~st[c].open
        /\ UNCHANGED vars

Next ==
    \/ \E c \in Conns :
        \/ \E b \in Bytes : PeerWrite(c, b)
        \/ PeerShut(c) \/ PeerGone(c) \/ PeerRead(c) \/ Flush(c) \/ Read(c) \/ Tick(c) \/ Close(c)
        \/ \E a \in ({0} \cup AnswerSizes) : Dispatch(c, a)
        \/ \E a \in AnswerSizes, j \in 1..Len(calls[c]) : Complete(c, a, j)
    \/ Done

Spec == Init /\ [][Next]_vars

\* The server's own steps are weakly fair; the peers' are not (a peer may never read, never write again, and a call
\* may never be answered).
Fairness ==
    \A c \in Conns :
        /\ WF_vars(Flush(c)) /\ WF_vars(Read(c)) /\ WF_vars(Tick(c)) /\ WF_vars(Close(c))
        /\ WF_vars(\E a \in ({0} \cup AnswerSizes) : Dispatch(c, a))
LiveSpec == Spec /\ Fairness

----------------------------------------------------------------------------------------------------------------
TypeOK ==
    /\ \A c \in Conns :
        /\ st[c].err \in Errs
        /\ st[c].off <= st[c].pf /\ st[c].pf <= Len(st[c].rx)
        /\ st[c].toff <= st[c].tlen
        /\ Len(st[c].head) <= HeadBytes
        /\ Len(inq[c]) <= KernelCap /\ outk[c] <= KernelCap

\* The connection stays up for every request it reads: it is closed only by its peer, or for a stopped reader.
ConnStaysUp == \A c \in Conns : st[c].err \in {"no", "peer", "stalled", "abandoned"}

\* No unfinished line is held past the limit: it is passed over, its head kept.
PartialBounded == \A c \in Conns : st[c].open /\ ~st[c].skip => Len(st[c].rx) - st[c].pf <= LineLimit

\* A request is refused for its length only when it is longer than the limit.
NoWrongRefusal == \A c \in Conns : ~st[c].wrong

\* A peer that stopped reading is closed once its clock reaches the limit.
StallBounded == \A c \in Conns : st[c].stall <= StallLimit

\* The end of a stream closes a connection only once its calls are answered (v1's answer_each).
EofAnswersFirst == ~cancelledAtEof

\* An answer is never replaced for its size: only behind ConnTxCap bytes queued after the one now being sent.
AnswersWhole == \A c \in Conns : ~st[c].cut
\* A peer that only ended its own stream is never cut off from a call still running.
HalfClosedWaits == \A c \in Conns : st[c].err = "abandoned" => gone[c]

\* What the endpoint holds stays near its budget: past it by at most, for each connection, one read and a kept head
\* (an unfinished line read at the budget), and what it may owe once behind: AtBudgetStop, one answer or error line
\* that passes the bounds, and one more error line. When answers may be larger than the small ones that always pass,
\* each connection may hold besides one being sent, ConnTxCap queued behind it, and one more taken whole.
LargestNeed == IF AnswerSizes = {} THEN 0 ELSE 1 + CHOOSE a \in AnswerSizes : \A b \in AnswerSizes : b <= a
Large == IF LargestNeed <= AlwaysQueued THEN 0 ELSE ConnTxCap + 2 * LargestNeed
HeldBounded ==
    SumKept(Conns) <= Budget + Cardinality(Conns) *
                        (ReadChunk + HeadBytes + AtBudgetStop + Max(AlwaysQueued, OwedSize) + OwedSize + Large)

\* Liveness: once every peer has gone and everything it sent has been taken in, every connection closes, whether or
\* not its calls are ever answered (a call with no deadline included). A peer that only ended its stream is waited for.
\* (A request still waiting in the kernel behind a budget that the connection's own unanswered calls fill is not
\* covered: its stream's end cannot be seen past it without reading it.)
AllGoneCloses == (\A c \in Conns : gone[c] /\ Len(inq[c]) = 0) ~> (\A c \in Conns : ~st[c].open)

StallConstraint == \A c \in Conns : st[c].stall <= StallLimit + 1 /\ st[c].eofWait <= EofWaitLimit + 1
=================================================================================================================
