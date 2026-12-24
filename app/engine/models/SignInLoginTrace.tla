------------------------- MODULE SignInLoginTrace -------------------------
\* The walk's trace (app/tests/sign_in_login_walk.cpp) over the real SignInRoute, SignInLogins, WalledProcessRunner,
\* AsyncJobCoordinator and DriverSessionManager, checked step by step against SignInLogin.
EXTENDS SignInLogin, SignInLoginTraceData, Sequences, TLC

VARIABLE cursor
allVars == <<cursor, vars>>

Step(e) ==
    CASE e.op = "refuse"        -> Refuse(e.account)
      [] e.op = "person_again"  -> PersonStartsAgain(e.account)
      [] e.op = "start"         -> Start(e.account)
      [] e.op = "already"       -> AlreadyRunning(e.account)
      [] e.op = "output"        -> Output(e.account)
      [] e.op = "land"          -> Land(e.account)
      [] e.op = "fail"          -> Fail(e.account)
      [] e.op = "cancel"        -> Cancel(e.account)
      [] e.op = "start_refused" -> StartRefused(e.account)
      [] OTHER                  -> FALSE

TraceInit == Init /\ cursor = 1

\* Stutters only at the trace's end: run without -deadlock, so a step the model does not allow deadlocks at once.
TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches ==
    LET e == Trace[cursor] IN
    \A a \in Accounts :
        /\ phase[a] = e.phase[a]
        /\ live[a] = e.live[a]
        /\ signedOut[a] = e.signedOut[a]
        /\ held[a] = e.held[a]
=============================================================================
