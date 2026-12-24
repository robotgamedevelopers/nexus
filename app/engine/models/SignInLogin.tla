---------------------------- MODULE SignInLogin ----------------------------
\* The vendor's login run for an account, and what its end does to the account (roadmap row 2.5, part 4):
\* app/engine/sign_in_login.{h,cpp} (SignInLogins) and app/engine/sign_in_route.cpp (SignInRoute), over
\* DriverSessionManager's account hold (app/drivers/sign_in.cpp). As v1.0.80: one sign-in flow per account at a time
\* (Hub::needSignIn, src/sync/hub.cpp:4221-4241), only the login landing signs the account in (Hub::signInEnrolled,
\* :4341-4409, then Drivers::signedIn), and the person's prompt in v1's supervisor branch lifts the session's own hold
\* but never signs the account in (supervisor.cpp:927-932; the hub keeps refused_).
\*
\* Per account a: the phase of its latest login run (none, started, output, landed, failed, cancelled), the count of
\* its runs the job coordinator holds whose end it has not yet handed back to the loop (live), how many runs it has had (bounded by MaxRuns), whether it is
\* signed out (DriverSessionManager::account_signed_out), whether its session is held for its login (sign_in_held), and
\* what last signed it in (cause). Bound to the code by app/tests/sign_in_login_walk.cpp (SignInLoginTrace).
EXTENDS Naturals

CONSTANTS
    Accounts,   \* e.g. {"a", "b"}
    MaxRuns,    \* login runs per account, e.g. 3
    Fault       \* "none" | "fail_signs_in" | "second_live" (reversed witnesses)

VARIABLES phase, live, runs, signedOut, held, cause

vars == <<phase, live, runs, signedOut, held, cause>>

Phases == {"none", "started", "output", "landed", "failed", "cancelled"}
Live == {"started", "output"}

TypeOK ==
    /\ phase \in [Accounts -> Phases]
    /\ live \in [Accounts -> 0..2]
    /\ runs \in [Accounts -> 0..MaxRuns]
    /\ signedOut \in [Accounts -> BOOLEAN]
    /\ held \in [Accounts -> BOOLEAN]
    /\ cause \in [Accounts -> {"none", "landing", "other"}]

Init ==
    /\ phase = [a \in Accounts |-> "none"]
    /\ live = [a \in Accounts |-> 0]
    /\ runs = [a \in Accounts |-> 0]
    /\ signedOut = [a \in Accounts |-> FALSE]
    /\ held = [a \in Accounts |-> FALSE]
    /\ cause = [a \in Accounts |-> "none"]

\* A driver on the account refuses its login (ErrorCode::NoCredential): the account is signed out, its session held.
Refuse(a) ==
    /\ signedOut' = [signedOut EXCEPT ![a] = TRUE]
    /\ held' = [held EXCEPT ![a] = TRUE]
    /\ UNCHANGED <<phase, live, runs, cause>>

\* The person's prompt in v1's supervisor branch: the session's hold lifts, the account stays signed out.
PersonStartsAgain(a) ==
    /\ held[a]
    /\ held' = [held EXCEPT ![a] = FALSE]
    /\ UNCHANGED <<phase, live, runs, signedOut, cause>>

\* /signin: a run starts unless one is live for the account (the witness second_live drops that guard).
Start(a) ==
    /\ runs[a] < MaxRuns
    /\ (Fault = "second_live" \/ phase[a] \notin Live)
    /\ phase' = [phase EXCEPT ![a] = "started"]
    /\ live' = [live EXCEPT ![a] = live[a] + 1]
    /\ runs' = [runs EXCEPT ![a] = runs[a] + 1]
    /\ UNCHANGED <<signedOut, held, cause>>

\* /signin while a run is live: nothing starts.
AlreadyRunning(a) ==
    /\ phase[a] \in Live
    /\ UNCHANGED vars

\* It printed whole lines (its link, its code).
Output(a) ==
    /\ phase[a] \in Live
    /\ live[a] > 0
    /\ phase' = [phase EXCEPT ![a] = "output"]
    /\ UNCHANGED <<live, runs, signedOut, held, cause>>

\* Its exit 0: the account is signed in, every session on it released.
Land(a) ==
    /\ phase[a] \in Live
    /\ live[a] > 0
    /\ phase' = [phase EXCEPT ![a] = "landed"]
    /\ live' = [live EXCEPT ![a] = live[a] - 1]
    /\ signedOut' = [signedOut EXCEPT ![a] = FALSE]
    /\ held' = [held EXCEPT ![a] = FALSE]
    /\ cause' = [cause EXCEPT ![a] = IF signedOut[a] THEN "landing" ELSE cause[a]]
    /\ UNCHANGED runs

\* Any other end: the account as it was (the witness fail_signs_in signs it in on a failure).
Fail(a) ==
    /\ phase[a] \in Live
    /\ live[a] > 0
    /\ phase' = [phase EXCEPT ![a] = "failed"]
    /\ live' = [live EXCEPT ![a] = live[a] - 1]
    /\ IF Fault = "fail_signs_in"
          THEN /\ signedOut' = [signedOut EXCEPT ![a] = FALSE]
               /\ held' = [held EXCEPT ![a] = FALSE]
               /\ cause' = [cause EXCEPT ![a] = IF signedOut[a] THEN "other" ELSE cause[a]]
          ELSE UNCHANGED <<signedOut, held, cause>>
    /\ UNCHANGED runs

Cancel(a) ==
    /\ phase[a] \in Live
    /\ live[a] > 0
    /\ phase' = [phase EXCEPT ![a] = "cancelled"]
    /\ live' = [live EXCEPT ![a] = live[a] - 1]
    /\ UNCHANGED <<runs, signedOut, held, cause>>

\* The runner refused the start (no seat for the connection): recorded failed, nothing runs.
StartRefused(a) ==
    /\ runs[a] < MaxRuns
    /\ phase[a] \notin Live
    /\ phase' = [phase EXCEPT ![a] = "failed"]
    /\ runs' = [runs EXCEPT ![a] = runs[a] + 1]
    /\ UNCHANGED <<live, signedOut, held, cause>>

Next ==
    \E a \in Accounts :
        \/ Refuse(a) \/ PersonStartsAgain(a) \/ Start(a) \/ AlreadyRunning(a) \/ Output(a)
        \/ Land(a) \/ Fail(a) \/ Cancel(a) \/ StartRefused(a)

Spec == Init /\ [][Next]_vars

\* One login per account at a time, and the coordinator holds a run exactly while its phase is live.
OneLive == \A a \in Accounts : live[a] <= 1
LiveMatchesPhase == \A a \in Accounts : (live[a] > 0) <=> (phase[a] \in Live)
\* Only a landing signs an account in; a session is held only while its account is signed out.
SignedInOnlyByLanding == \A a \in Accounts : cause[a] \in {"none", "landing"}
HeldOnlyWhileSignedOut == \A a \in Accounts : held[a] => signedOut[a]
=============================================================================
