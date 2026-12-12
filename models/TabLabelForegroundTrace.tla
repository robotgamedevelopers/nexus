----------------------- MODULE TabLabelForegroundTrace -----------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real code (the title *)
(* wait of src/terminal_watch.h, commitPollForeground and nexus::TabLabel, *)
(* driven as terminals.cpp drives them) is a behaviour of                 *)
(* TabLabelForeground.tla.                                                 *)
(*                                                                         *)
(* tests/model/label_foreground_walk.cpp writes TabLabelForegroundTraceData *)
(* .tla beside this module. It defines TraceTitles, TraceRemoteTitles,     *)
(* TraceRemotes, and Trace: one record per step, the step (op: start, end, *)
(* title, begin, read, commit or frame, with its argument) and every       *)
(* variable of the model as the code holds it after it.                    *)
(*                                                                         *)
(* Each step takes the model's action the record names; the invariant      *)
(* TraceMatches requires the model's state to equal the code's.            *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, TabLabelForegroundTraceData

VARIABLES remote, before, after, masking, tail, last, fg, prog, titled, owed, shared, phase, covers, polled, done,
          seen, taken, waiting, pending, l

F == INSTANCE TabLabelForeground WITH Titles <- TraceTitles, RemoteTitles <- TraceRemoteTitles,
                                      Remotes <- TraceRemotes

Matches(k) ==
    LET s == Trace[k].state IN
    /\ remote = s.remote /\ before = s.before /\ after = s.after /\ masking = s.masking /\ tail = s.tail
    /\ fg = s.fg /\ prog = s.prog /\ titled = s.titled /\ owed = s.owed
    /\ shared = s.shared /\ phase = s.phase /\ covers = s.covers /\ polled = s.polled /\ done = s.done
    /\ seen = s.seen /\ taken = s.taken /\ waiting = s.waiting /\ pending = s.pending

TraceMatches == Matches(l)

traceVars == <<remote, before, after, masking, tail, last, fg, prog, titled, owed, shared, phase, covers, polled, done,
               seen, taken, waiting, pending, l>>

TraceInit == l = 1 /\ F!FInit

Step(r) ==
    CASE r.op = "start"  -> F!SshStart(r.arg)
      [] r.op = "end"    -> F!SshEnd
      [] r.op = "title"  -> F!SetTitle(r.arg)
      [] r.op = "begin"  -> F!PollBegin
      [] r.op = "read"   -> F!PollRead
      [] r.op = "commit" -> F!PollCommit
      [] r.op = "frame"  -> F!Frame(r.late)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ Step(Trace[l + 1])

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

FTypeOK == F!FTypeOK
BeforeIsLocal == F!BeforeIsLocal
TailMasks == F!TailMasks
SessionNamed == F!SessionNamed
TitleShows == F!TitleShows

=============================================================================
