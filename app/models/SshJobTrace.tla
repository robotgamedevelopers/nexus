------------------------------ MODULE SshJobTrace ------------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real nexus_ssh job     *)
(* script and the server's reading of it (app/broker/ssh_job.h:           *)
(* job_script, job_command, job_reply) is a behaviour of SshJob.tla. The   *)
(* trace is written by app/tests/ssh_job_walk.cpp as SshJobTraceData.tla,  *)
(* beside                                                                  *)
(* this module. Each record names the step and the state after it;        *)
(* TraceMatches requires the spec's to equal the code's. The model's       *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam, where the walk plays a part and the code does not run:        *)
(* - ssh: the walk runs the remote command line job_command builds with    *)
(*   /bin/sh -c in a home of its own, as sshd runs it with the login shell;*)
(* - the command: a loop that ends when the walk writes its exit code      *)
(*   (Finish); endedBy is the walk's truth of what ended it;               *)
(* - a call given up: the walk kills a waiting call's process group;       *)
(* - a day passing: the walk sets the job's files a day and more back.     *)
(* The job's state (job, code) is read off its directory, and what the AI  *)
(* is told (told, toldCode, toldCapped) off job_reply's answers; each      *)
(* out file's size and cap mark (out, capped) off its files; a write is a  *)
(* byte the command prints when the walk asks, a drain the capper's end    *)
(* read off the processes (piped is the walk's truth).                     *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, SshJobTraceData

VARIABLES job, code, endedBy, aged, told, toldCode, reported, out, capped, piped, toldCapped, steps, i

M == INSTANCE SshJob WITH Jobs <- TraceJobs, Codes <- TraceCodes, MaxSteps <- TraceMaxSteps, Cap <- TraceCap

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "start"  -> M!Start(r.j)
      [] r.op = "finish" -> M!Finish(r.j, r.c)
      [] r.op = "wait"   -> M!Wait(r.j)
      [] r.op = "giveup" -> M!GiveUp(r.j)
      [] r.op = "age"    -> M!Age(r.j)
      [] r.op = "write"  -> M!Write(r.j)
      [] r.op = "drain"  -> M!Drain(r.j)
      [] OTHER           -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ job = r.job /\ code = r.code /\ endedBy = r.endedBy /\ aged = r.aged /\ told = r.told
             /\ toldCode = r.toldCode /\ reported = r.reported /\ out = r.out /\ capped = r.capped
             /\ piped = r.piped /\ toldCapped = r.toldCapped /\ steps = r.steps

traceVars == <<job, code, endedBy, aged, told, toldCode, reported, out, capped, piped, toldCapped, steps, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The model's spec (without its fairness, which a finite trace cannot meet) and its invariants, checked on the trace.
SshJobSpec == M!SafeSpec
TypeOK == M!TypeOK
EndsOnlyByItself == M!EndsOnlyByItself
ExitTruthful == M!ExitTruthful
RunningTruthful == M!RunningTruthful
ExitNeverLost == M!ExitNeverLost
OutBounded == M!OutBounded
CappedTruthful == M!CappedTruthful
=============================================================================
