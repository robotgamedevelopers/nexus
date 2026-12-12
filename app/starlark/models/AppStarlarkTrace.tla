-------------------------- MODULE AppStarlarkTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a seeded walk of the real             *)
(* StarlarkHost (app/starlark/tests/starlark_walk.cpp) is a behaviour of   *)
(* AppStarlark.tla (Mode = "good" for normal traces; witness configs in    *)
(* witnesses/ check faulted traces against named safety invariants).       *)
(***************************************************************************)
EXTENDS AppStarlark, AppStarlarkTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "begin_reload"   -> BeginReload(r.b)
      [] r.op = "fail_syntax"    -> FailSyntax(r.b)
      [] r.op = "run_tests"      -> RunSelfTests(r.pass)
      [] r.op = "activate"       -> Activate
      [] r.op = "abort_reload"   -> AbortReload
      [] r.op = "reader_sample"  -> ReaderSample(r.reader)
      [] r.op = "start_eval"     -> StartEval(r.looping)
      [] r.op = "step_eval"      -> StepEval /\ evalState' = r.evalState
      [] r.op = "request_secret" -> RequestSecret(r.secret)
      [] OTHER                   -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext == IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars
TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    /\ live = Trace[cursor].live
    /\ generation = Trace[cursor].generation
    /\ hasLive = Trace[cursor].hasLive
    /\ readerView = Trace[cursor].readerView
    /\ evalState = Trace[cursor].evalState
    /\ evalSteps = Trace[cursor].evalSteps
    /\ exposedSecret = Trace[cursor].exposedSecret
=============================================================================
