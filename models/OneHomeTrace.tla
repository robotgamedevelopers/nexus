---------------------------- MODULE OneHomeTrace ----------------------------
\* A walk of the code (tests/model/one_home_walk.cpp: the Supervisor with the command the server gives it, home.h
\* addMemory and oldHomesGranted; its account switched, its harness restarted, its old homes taken away, given and let
\* go of) replayed in OneHome.tla. Each row is one step and the code's state after it; the step must be one the
\* model's action takes to that state. A step no action takes there is a deadlock (deadlock checking stays on), and
\* the model's invariants are checked on the trace.
EXTENDS Naturals, Sequences, TLC, OneHomeTraceData

VARIABLES account, configured, done, seen, running, working, held, mem, dacct, i

Q == INSTANCE OneHome WITH Accounts <- TraceAccounts, Dirs <- TraceDirs, Memory <- TraceMemory, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "prompt"  -> Q!Prompt
      [] r.op = "finish"  -> Q!Finish
      [] r.op = "switch"  -> Q!Switch(r.arg)
      [] r.op = "restart" -> Q!Restart
      [] r.op = "drop"    -> Q!Drop(r.arg)
      [] r.op = "add"     -> Q!Add(r.arg)
      [] r.op = "moved"   -> Q!Moved(r.arg)
      [] r.op = "sync"    -> Q!Sync
      [] OTHER            -> FALSE

\* The state after the step is the code's in record r: what the walk holds, and, while a driver runs, what the
\* driver was started with (its --read-dir and --memory-dir, read off its argv).
Is(r) ==
    /\ account' = r.account /\ configured' = r.configured /\ done' = r.done /\ seen' = r.seen
    /\ running' = r.running /\ working' = r.working
    /\ r.running => held' = r.held /\ mem' = r.mem

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
        /\ account = r.account /\ configured = r.configured /\ done = r.done /\ seen = r.seen
        /\ running = r.running /\ working = r.working
        /\ r.running => held = r.held /\ mem = r.mem

traceVars == <<account, configured, done, seen, running, working, held, mem, dacct, i>>

TraceInit == Q!Init /\ account = TraceAccount /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
NeverWider == Q!NeverWider
SeenConfigured == Q!SeenConfigured
MemorySame == Q!MemorySame
TurnEndsOnlyAtFinish == Q!TurnEndsOnlyAtFinish
=============================================================================
