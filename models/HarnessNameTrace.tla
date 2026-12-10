------------------------- MODULE HarnessNameTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the Claude driver's reader *)
(* of Claude Code's session name (drivers/claude/src/session-title.ts      *)
(* SessionTitle: learn, check) is a behaviour of HarnessName.tla. The      *)
(* trace is written by drivers/claude/test/title-walk.ts (a seeded random  *)
(* walk that writes the session files in memory, in pieces, with other     *)
(* lines between the titles, reads them in small chunks, moves the harness *)
(* to new sessions and starts new readers) as HarnessNameTraceData.tla     *)
(* beside this module. Each record names the step, with its arguments,    *)
(* and the reader's state after it in the model's terms (its byte place as *)
(* the whole title lines before it, plus one when it is inside a title     *)
(* line), the server's name and the lines written. TraceMatches requires   *)
(* the spec's state and writes to equal the code's; a step the spec cannot *)
(* take is a deadlock. The model's properties are checked on the trace.    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, HarnessNameTraceData

VARIABLES sess, log, part, dsess, off, custom, ai, said, shown, wrote, restarts, i

D == INSTANCE HarnessName WITH Names <- TraceNames, MaxEntries <- TraceMaxEntries, MaxSessions <- TraceMaxSessions,
                               MaxRestarts <- TraceMaxRestarts

ASSUME Len(Trace) >= 1

G == D!Good

Step(r) ==
    CASE r.op = "begin"   -> D!BeginWith(r.k, r.n)
      [] r.op = "finish"  -> D!Finish
      [] r.op = "switch"  -> D!Switch
      [] r.op = "learn"   -> D!LearnWith(G)
      [] r.op = "check"   -> D!CheckWith(G)
      [] r.op = "restart" -> D!Restart
      [] OTHER            -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => LET r == Trace[i - 1] IN
    /\ sess = r.sess /\ dsess = r.dsess /\ off = r.off /\ custom = r.custom /\ ai = r.ai /\ said = r.said
    /\ shown = r.shown /\ wrote = r.wrote

traceVars == <<sess, log, part, dsess, off, custom, ai, said, shown, wrote, restarts, i>>

TraceInit == D!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec and its properties, checked on the trace.
HarnessNameSpec == D!Spec
TypeOK == D!TypeOK
WholeLines == D!WholeLines
HeldIsRead == D!HeldIsRead
Follows == D!Follows
ShownIsSaid == D!ShownIsSaid
OnlyChanges == D!OnlyChanges
=============================================================================
