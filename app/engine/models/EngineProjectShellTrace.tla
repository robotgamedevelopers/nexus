----------------------- MODULE EngineProjectShellTrace -----------------------
(* tests/engine_project_shell_walk.cpp: a seeded walk over the real ProjectShell, WalledProcessRunner and
   AsyncJobCoordinator, whose state after every step is what is recorded here. Run without -nodeadlock: a step the
   model does not allow is a deadlock before the end of the trace. *)
EXTENDS EngineProjectShell, EngineProjectShellTraceData, TLC

VARIABLE cursor

Step(e) ==
    CASE e.op = "open"     -> Open(e.arg)
      [] e.op = "close"    -> Close(e.arg)
      [] e.op = "ask"      -> Ask(e.arg, FALSE, FALSE)
      [] e.op = "asks"     -> Ask(1, FALSE, TRUE)
      [] e.op = "ssh"      -> Ask(e.arg, TRUE, FALSE)
      [] e.op = "sshs"     -> Ask(1, TRUE, TRUE)
      [] e.op = "starts"   -> Starts(e.arg)
      [] e.op = "read"     -> Read(e.arg)
      [] e.op = "launch"   -> Launch(e.arg)
      [] e.op = "fails"    -> Fails(e.arg)
      [] e.op = "publish"  -> Publish(e.arg)
      [] e.op = "begin"    -> Begin(e.arg)
      [] e.op = "group"    -> Fork(e.arg, "group")
      [] e.op = "away"     -> Fork(e.arg, "away")
      [] e.op = "exit"     -> Exit(e.arg)
      [] e.op = "deadline" -> Deadline(e.arg)
      [] e.op = "end"      -> End(e.arg)
      [] e.op = "giveup"   -> GiveUp(e.arg)
      [] e.op = "message"  -> Message(e.arg = 1)
      [] e.op = "look"     -> Look
      [] e.op = "press"    -> Press
      [] e.op = "turn"     -> NewTurn
      [] e.op = "stop"     -> Stop
      [] e.op = "resume"   -> Resume
      [] e.op = "deliver"  -> Deliver
      [] OTHER             -> FALSE

TraceInit == Init /\ cursor = 1
TraceNext ==
    IF cursor < Len(Trace)
    THEN cursor' = cursor + 1 /\ Step(Trace[cursor'])
    ELSE UNCHANGED <<cursor, vars>>
TraceSpec == TraceInit /\ [][TraceNext]_<<cursor, vars>>

\* What the code can be asked: the answers it gave and their words, the calls it lists, the processes it left, how often
\* each command was started on its machine and stands on the ledger, and the jobs its coordinator still has.
Matches ==
    LET e == Trace[cursor] IN
    /\ asked = Len(e.told)
    /\ Cardinality({r \in Calls : listed[r]}) = e.listed
    /\ Cardinality({r \in Calls : Undecided(r) /\ phase[r] /= "read"}) = e.jobs
    /\ \A r \in 1..asked :
        /\ told[r] = e.told[r]
        /\ (told[r] = 1 => said[r] = e.said[r])
        /\ alive[r] = e.alive[r]
        /\ kept[r] = e.kept[r]
        /\ e.starts[r] = (IF far[r] = "none" THEN 0 ELSE 1)
=============================================================================
