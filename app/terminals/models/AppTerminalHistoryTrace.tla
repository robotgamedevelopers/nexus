----------------------- MODULE AppTerminalHistoryTrace -----------------------
(* Trace validation of AppTerminalHistory over the real KeptLines, TerminalServerLink, TerminalWindowLink and
   paint_terminal (app/terminals/tests/terminal_history_walk.cpp, which writes AppTerminalHistoryTraceData.tla), the
   emulator at each end the walk's own, of capacity TraceCap. After each step the walk records the lines each place
   holds and their first number; the model's step of the same name must give the same. *)
EXTENDS Integers, Sequences, TLC, AppTerminalHistoryTraceData

VARIABLES srv, kept, win, emu, painted, alt, emuAlt, next, l

H == INSTANCE AppTerminalHistory WITH Cap <- TraceCap, MaxLine <- TraceMaxLine, MaxTake <- TraceMaxTake, Bug <- "none"

modelVars == <<srv, kept, win, emu, painted, alt, emuAlt, next>>
traceVars == <<srv, kept, win, emu, painted, alt, emuAlt, next, l>>

TraceMatches ==
    LET s == Trace[l] IN
    /\ srv = s.srv /\ kept = s.kept /\ win = s.win /\ emu = s.emu

TraceInit == l = 1 /\ H!Init

Step(s) ==
    CASE s.op = "scroll" -> H!Scroll(s.n)
      [] s.op = "take"   -> H!Take(s.n)
      [] s.op = "clear"  -> H!Clear(s.n)
      [] s.op = "switch" -> H!Switch
      [] s.op = "follow" -> H!Follow
      [] s.op = "send"   -> H!Send
      [] s.op = "paint"  -> H!Paint
      [] OTHER           -> FALSE

TraceNext == l < Len(Trace) /\ l' = l + 1 /\ Step(Trace[l + 1])
\* A step the model cannot take: the record moves on alone, and does not match, since each changes what is compared, or
\* (switch) is one the model can always take, or (paint) is recorded only when something was painted.
Stuck == l < Len(Trace) /\ ~ENABLED TraceNext /\ l' = l + 1 /\ srv' = [first |-> -1, lines |-> <<>>]
         /\ UNCHANGED <<kept, win, emu, painted, alt, emuAlt, next>>
Rest == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Stuck \/ Rest]_traceVars

TypeOK == H!TypeOK
FollowIsExact == H!FollowIsExact
SendIsExact == H!SendIsExact
PaintIsExact == H!PaintIsExact
=============================================================================
