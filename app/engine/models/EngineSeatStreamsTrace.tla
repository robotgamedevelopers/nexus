------------------------------ MODULE EngineSeatStreamsTrace ------------------------------
\* Binds EngineSeatStreams to the real SeatStreams: app/tests/engine_seat_streams_walk.cpp drives the C++ objects at
\* the model's size, one step at a time, and records each step and the code's own state after it (every buffer, offset
\* and flag of every connection, and both pipes). Each recorded step must be a step of the model, and the state the
\* model reaches must equal the state the code recorded (Matches).
EXTENDS EngineSeatStreams, EngineSeatStreamsTraceData, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "write"     -> PeerWrite(r.c, r.b)
      [] r.op = "shut"      -> PeerShut(r.c)
      [] r.op = "gone"      -> PeerGone(r.c)
      [] r.op = "peer_read" -> PeerRead(r.c)
      [] r.op = "flush"     -> Flush(r.c)
      [] r.op = "read"      -> Read(r.c)
      [] r.op = "dispatch"  -> Dispatch(r.c, r.a)
      [] r.op = "complete"  -> Complete(r.c, r.a, r.j)
      [] r.op = "tick"      -> Tick(r.c)
      [] r.op = "close"     -> Close(r.c)
      [] OTHER              -> FALSE

TraceInit == Init /\ peerReads = TracePeerReads /\ cursor = 1

\* Stutters only at the end of Trace; never run with -deadlock (a step the model does not allow deadlocks at once).
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET r == Trace[cursor] IN
    /\ HeldAll = r.held
    /\ UnsentAll = r.unsent
    /\ \A c \in Conns :
        /\ st[c].open = r.open[c]
        /\ calls[c] = r.calls[c]
        /\ inq[c] = r.inq[c]
        /\ outk[c] = r.outk[c]
        /\ shut[c] = r.shut[c]
        /\ gone[c] = r.gone[c]
        /\ written[c] = r.written[c]
        /\ st[c].open =>
            LET k == r.conn[c] IN
            /\ st[c].rx = k.rx /\ st[c].off = k.off /\ st[c].pf = k.pf
            /\ st[c].skip = k.skip /\ st[c].over = k.over /\ st[c].head = k.head
            /\ st[c].tlen = k.tlen /\ st[c].toff = k.toff /\ st[c].tfirst = k.tfirst
            /\ st[c].stall = k.stall /\ st[c].taken = k.taken /\ st[c].eofWait = k.eofWait
            /\ st[c].eof = k.eof /\ st[c].err = k.err
=============================================================================================
