----------------------- MODULE AppTerminalFramesTrace -----------------------
(* Trace validation of AppTerminalFrames over the real TerminalServerLink and TerminalWindowLink
   (tests/terminal_frames_walk.cpp, which writes AppTerminalFramesTraceData.tla), with the code's own credit: after every
   tick the walk records the state in flight, what the window holds, and how many messages are on the way each way. The
   walk begins at a quiet link that shows version 0. *)
EXTENDS Integers, Sequences, TLC, AppTerminalFramesTraceData

VARIABLES ver, srv, win, s2w, w2s, links, extra, l

T == INSTANCE AppTerminalFrames WITH Credit <- TraceCredit, Most <- TraceMost, Step <- 2, MaxVer <- 1000000,
    MaxLinks <- 1000000, MaxExtra <- 1000000, Bug <- "none"

modelVars == <<ver, srv, win, s2w, w2s, links, extra>>
traceVars == <<ver, srv, win, s2w, w2s, links, extra, l>>

TraceMatches ==
    LET s == Trace[l] IN
    /\ ver = s.ver
    /\ srv.heard = s.heard /\ srv.going = s.going /\ srv.num = s.num /\ srv.sent = s.sent /\ srv.taken = s.taken
    /\ win.linked = s.linked /\ win.current = s.current /\ win.held = s.held
    /\ Len(s2w) = s.s2w /\ Len(w2s) = s.w2s

TraceInit ==
    /\ l = 1
    /\ ver = 0
    /\ srv = [heard |-> TRUE, going |-> FALSE, num |-> Trace[1].num, sent |-> Trace[1].sent, taken |-> Trace[1].taken,
              v |-> 0, shown |-> 0, whole |-> FALSE, all |-> FALSE, era |-> 0]
    /\ win = [due |-> FALSE, linked |-> TRUE, current |-> TRUE, broken |-> FALSE, mute |-> FALSE,
              stage |-> 0, ack |-> 0, count |-> 1, held |-> 0]
    /\ s2w = <<>> /\ w2s = <<>> /\ links = 0 /\ extra = 0

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ LET s == Trace[l + 1] IN
       CASE s.op = "server" -> T!ServerTick(s.k)
         [] s.op = "window" -> T!WindowTick(s.k)
         [] s.op = "word"   -> T!Word
         [] s.op = "change" -> T!Change
         [] s.op = "relink" -> T!Relink
         [] s.op = "swap"   -> T!Swap
         [] OTHER           -> FALSE

\* A step the model cannot take: the record moves on and the state stays, so TraceMatches judges it.
Stay ==
    /\ l = Len(Trace) \/ ~ENABLED TraceNext
    /\ l' = (IF l < Len(Trace) THEN l + 1 ELSE l)
    /\ UNCHANGED modelVars

TraceSpec == TraceInit /\ [][TraceNext \/ Stay]_traceVars

TypeOK == T!TypeOK
Bounded == T!Bounded
NeverMute == T!NeverMute
=============================================================================
