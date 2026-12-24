--------------------------- MODULE JobLedgerTrace ---------------------------
(***************************************************************************)
(* Trace validation: a trace of the real ledger, sweeps and finish_ssh     *)
(* (app/engine/job_ledger.h, app/broker/ssh_github.cpp), written by        *)
(* app/tests/job_ledger_walk.cpp as JobLedgerTraceData.tla, is a behaviour *)
(* of JobLedger.tla. Read off the code after every step: row (the store's  *)
(* rows, which must be the ledger's), whether the call is open, whether a  *)
(* sweep's ask is under way. The walk plays the machines (remote, said),   *)
(* the calls' ends, the AI, the store's refusals, the server's death and   *)
(* the clock (one step: half of kNoRecordBelievedAfterSeconds).            *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, JobLedgerTraceData

VARIABLES up, row, call, remote, age, ask, said, let, crashes, i

M == INSTANCE JobLedger WITH Decls <- {1, 2}, Believe <- 2, MaxCrashes <- 1000000, Fault <- "none"

mvars == <<up, row, call, remote, age, ask, said, let, crashes>>
traceVars == <<up, row, call, remote, age, ask, said, let, crashes, i>>

Step(r) ==
    CASE r.op = "declare"    -> M!Declare(r.d, r.ok)
      [] r.op = "sshstarts"  -> M!SshStarts(r.d)
      [] r.op = "running"    -> M!ReplyRunning(r.d)
      [] r.op = "ended"      -> M!ReplyEnded(r.d)
      [] r.op = "notreached" -> M!ReplyNotReached(r.d)
      [] r.op = "cut"        -> M!ReplyCut(r.d)
      [] r.op = "none"       -> M!ReplyNone(r.d, r.ok)
      [] r.op = "reuse"      -> M!Reuse(r.d)
      [] r.op = "begins"     -> M!Begins(r.d)
      [] r.op = "never"      -> M!NeverBegins(r.d)
      [] r.op = "jobends"    -> M!JobEnds(r.d)
      [] r.op = "ask"        -> M!Ask({r.asks[k] : k \in 1..Len(r.asks)})
      [] r.op = "looks"      -> M!Looks(r.d)
      [] r.op = "answer"     -> M!Answer(r.d)
      [] r.op = "unreached"  -> M!Unreached(r.d)
      [] r.op = "ownrelease" -> M!OwnRelease(r.d)
      [] r.op = "pause"      -> M!Pause
      [] r.op = "crash"      -> M!Crash
      [] r.op = "start"      -> M!Start
      [] r.op = "tick"       -> M!Tick
      [] r.op = "nothing"    -> UNCHANGED mvars
      [] OTHER               -> FALSE

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ up = r.up /\ row = r.row /\ call = r.call /\ remote = r.remote /\ said = r.said
             /\ \A d \in {1, 2} : (ask[d] # "none") = r.asked[d]

TraceInit == M!Init /\ i = 1
TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == M!TypeOK
NeverForgotten == M!NeverForgotten
=============================================================================
