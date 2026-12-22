--------------------------- MODULE UsageBookTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the C++ usage book         *)
(* (app/drivers/usage_book.h, run on a store that is closed and opened     *)
(* again at each restart) is a behaviour of UsageBook.tla. The trace is    *)
(* written by app/drivers/tests/usage_book_walk.cpp as UsageBookTraceData. *)
(* Each record names the step (an operation, then one flush) and the       *)
(* code's state after it: the windows it keeps, its fallback credits, the  *)
(* session's tokens and whether the harness reported totals, the login its *)
(* readings are kept under (0 for none kept), whether the                  *)
(* flush committed, and its credits left for a Fable model and another. TraceMatches requires the spec's to equal the code's; a step   *)
(* the spec cannot take is a deadlock. The model's invariants are checked  *)
(* on the trace.                                                           *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, UsageBookTraceData

VARIABLES win, fb, tok, saw, total, stale, restarts, last, login, known, live, i

M == INSTANCE UsageBook WITH Cap <- TraceCap, Pcts <- TracePcts, Toks <- TraceToks, MaxTok <- TraceMaxTok,
                             MaxRestarts <- TraceMaxRestarts, Logins <- TraceLogins, Bug <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "report"   -> M!Report(r.w, r.p)
      [] r.op = "api"      -> M!ReportApi(r.w, r.p)
      [] r.op = "limit"    -> M!Limit
      [] r.op = "answered" -> M!Answered
      [] r.op = "verified" -> M!Verified(r.a, r.b, r.c, r.f)
      [] r.op = "forget"   -> M!Forget
      [] r.op = "setknown" -> M!SetKnown(r.l)
      [] r.op = "live"     -> M!Live(r.n)
      [] r.op = "usage"    -> M!SessUsage(r.n)
      [] r.op = "done"     -> M!Done(r.n)
      [] r.op = "clear"    -> M!Clear
      [] r.op = "restart"  -> M!Restart
      [] OTHER             -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ win = r.win /\ fb = r.fb /\ tok = r.tok /\ saw = r.saw /\ last.wrote = r.wrote
             /\ M!Kept(win, fb, login)[3] = r.login
             /\ M!Left(win, fb, "fable") = r.lf /\ M!Left(win, fb, "other") = r.lo

traceVars == <<win, fb, tok, saw, total, stale, restarts, last, login, known, live, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

UsageBookSpec == M!Spec
TypeOK == M!TypeOK
CapRespected == M!CapRespected
MarkGoesOnRelief == M!MarkGoesOnRelief
ReportKept == M!ReportKept
Durable == M!Durable
NoDoubleCount == M!NoDoubleCount
NoApiWindows == M!NoApiWindows
CommitOnlyOnChange == M!CommitOnlyOnChange
LiveReplaced == M!LiveReplaced
=============================================================================
