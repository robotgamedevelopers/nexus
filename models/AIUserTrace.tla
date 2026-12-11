---------------------------- MODULE AIUserTrace ----------------------------
\* A walk of the code (tests/model/ai_user_walk.cpp: planSwitch and planBack refused or not, each plan's stages run in
\* the code's order (the hold as Drivers::holdAI answers it), seedDecision at a launch and takeAway at the last leave) replayed in AIUser.tla. Each row is one
\* step and the code's state after it; the step must be one the model's action takes to that state. A step no action
\* takes there is a deadlock (deadlock checking stays on), and the model's invariants are checked on the trace.
EXTENDS Naturals, Sequences, TLC, AIUserTraceData

VARIABLES runsAs, owner, acl, driverAs, busy, signin, step, held, live, store, file, seeded, holders, spent, i

Q == INSTANCE AIUser WITH Fault <- "none", MaxToken <- 64   \* the walk's kMaxToken: a trace is one behaviour, so tokens can run long

ASSUME Len(Trace) >= 1

modelVars == <<runsAs, owner, acl, driverAs, busy, signin, step, held, live, store, file, seeded, holders, spent>>

\* A switch or back the code refused: one the model does not take either, nothing changed.
Refused == ~ENABLED (Q!Switch \/ Q!Back \/ Q!BackFinish) /\ UNCHANGED modelVars

Step(r) ==
    CASE r.op = "start_turn"   -> Q!StartTurn
      [] r.op = "end_turn"     -> Q!EndTurn
      [] r.op = "driver_exit"  -> Q!DriverExit
      [] r.op = "signin_begin" -> Q!SignInBegin
      [] r.op = "signin_end"   -> Q!SignInEnd
      [] r.op = "refused"      -> Refused
      [] r.op = "switch"       -> Q!Switch
      [] r.op = "back"         -> Q!Back
      [] r.op = "back_finish"  -> Q!BackFinish
      [] r.op = "hold"         -> Q!Hold
      [] r.op = "acl"          -> Q!GrantAcl
      [] r.op = "chown"        -> Q!Chown
      [] r.op = "apply"        -> Q!Apply
      [] r.op = "back_chown"   -> Q!BackChown
      [] r.op = "back_acl"     -> Q!BackAcl
      [] r.op = "back_apply"   -> Q!BackApply
      [] r.op = "release"      -> Q!Release
      [] r.op = "expire"       -> Q!Expire
      [] r.op = "launch"       -> Q!Launch
      [] r.op = "join"         -> Q!Join
      [] r.op = "use"          -> Q!Use
      [] r.op = "renew"        -> Q!Renew
      [] r.op = "send_back"    -> Q!SendBack
      [] r.op = "leave"        -> Q!Leave
      [] r.op = "crash"        -> Q!Crash
      [] r.op = "signin"       -> Q!SignIn
      [] OTHER                 -> FALSE

Is(r) ==
    /\ runsAs' = r.runsAs /\ owner' = r.owner /\ acl' = r.acl /\ driverAs' = r.driverAs /\ busy' = r.busy
    /\ signin' = r.signin /\ step' = r.step /\ held' = r.held /\ live' = r.live /\ store' = r.store /\ file' = r.file
    /\ seeded' = r.seeded /\ holders' = r.holders /\ spent' = r.spent

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
        /\ runsAs = r.runsAs /\ owner = r.owner /\ acl = r.acl /\ driverAs = r.driverAs /\ busy = r.busy
        /\ signin = r.signin /\ step = r.step /\ held = r.held /\ live = r.live /\ store = r.store /\ file = r.file
        /\ seeded = r.seeded /\ holders = r.holders /\ spent = r.spent

traceVars == <<modelVars, i>>

TraceInit == Q!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
PersonKeeps == Q!PersonKeeps
TurnCanWrite == Q!TurnCanWrite
NoDriverDuringWalk ==
    [][(owner' # owner \/ acl' # acl \/ runsAs' # runsAs) => (held /\ driverAs = "none")]_traceVars
NeverSpent == Q!NeverSpent
LiveKept == Q!LiveKept
=============================================================================
