---------------------------- MODULE LoginSwitch ----------------------------
\* A conversation's login switch (src/sync/hub.cpp: the SignInClaim that names a session and another of its AI's
\* accounts, switchTo, switchSignedIn, dropSwitches; docs/accounts.md "Switching accounts"). Glenn's rules, 2026-11-25:
\*   - /login of another account: the conversation stays on its account until the new sign-in succeeds; on success it
\*     moves at once, and its driver (which reads the login of the account it started on) is ended, so the next one
\*     starts on the new account's login alone;
\*   - a sign-in that fails, is declined or expires changes nothing;
\*   - the old account's own saved login stays: switching back needs no sign-in;
\*   - /logout deletes an account's saved login; no driver runs on it after.
\* And of 2026-12-01 ("nexus says 'sign in with this account', i go to the browser and sign in to that account. the
\* end." and "Stop with the silly cross-account shit."):
\*   - a sign-in started for one account that the person finishes as another of the accounts here is never refused:
\*     the login is kept under the account it is (SignInAs; nexus-claude-auth file_login, Hub::signInEnrolledAs), and
\*     the conversations that asked move to that account.
\* Every account here has a login of its own (accounts/<name>/); a driver holds the login of the account it started on.
\*
\* Reversed witnesses (models/witnesses): WSwitchBeforeSignIn, the behaviour before the fix (the account picker moved the
\* conversation first and signed in after, so a declined sign-in left it on an account with no login), is rejected by
\* SwitchLandsSignedIn; WLogoutKeepsDriver (a sign-out that leaves the driver running on the login it deleted) is
\* rejected by DriverOnSignedIn; WSignInAsMisfiled (a login kept under the account the sign-in was started for,
\* whoever signed in) is rejected by LoginIsItsAccounts.
EXTENDS FiniteSets

CONSTANTS Accounts, Sessions, None

VARIABLES
    on,         \* each session's account
    by,         \* how it came to be there: "start", "switch" or "logout" (the account it is on was signed out)
    signedIn,   \* the accounts with a saved login
    flow,       \* each account's sign-in: "none" or "running"
    pending,    \* each account: the sessions that move to it when its sign-in succeeds
    driver,     \* each session's driver: the account whose login it read at its start, or None
    login       \* each account: whose login is saved under it (the identity that signed in), or None

vars == <<on, by, signedIn, flow, pending, driver, login>>

Init ==
    /\ on \in [Sessions -> Accounts]
    /\ by = [s \in Sessions |-> "start"]
    /\ signedIn \in SUBSET Accounts
    /\ flow = [a \in Accounts |-> "none"]
    /\ pending = [a \in Accounts |-> {}]
    /\ driver = [s \in Sessions |-> None]
    /\ login = [a \in Accounts |-> IF a \in signedIn THEN a ELSE None]

\* /login of b from session s, on another account: an account signed in already takes it at once; otherwise its
\* sign-in runs and s waits on it, where it is.
Claim(s, b) ==
    /\ b # on[s]
    /\ IF b \in signedIn
       THEN /\ on' = [on EXCEPT ![s] = b]
            /\ by' = [by EXCEPT ![s] = "switch"]
            /\ UNCHANGED <<flow, pending>>
       ELSE /\ flow' = [flow EXCEPT ![b] = "running"]
            /\ pending' = [pending EXCEPT ![b] = @ \cup {s}]
            /\ UNCHANGED <<on, by>>
    /\ UNCHANGED <<signedIn, driver, login>>

\* b's sign-in succeeds: its login is saved, and every session waiting on it moves to it.
SignInOk(b) ==
    /\ flow[b] = "running"
    /\ signedIn' = signedIn \cup {b}
    /\ flow' = [flow EXCEPT ![b] = "none"]
    /\ on' = [s \in Sessions |-> IF s \in pending[b] THEN b ELSE on[s]]
    /\ by' = [s \in Sessions |-> IF s \in pending[b] THEN "switch" ELSE by[s]]
    /\ pending' = [pending EXCEPT ![b] = {}]
    /\ login' = [login EXCEPT ![b] = b]
    /\ UNCHANGED driver

\* b's sign-in ends with a login that is c's: the person signed in as c in the browser. Nothing is refused. The login
\* is kept under c, so c is the account signed in (a sign-in of c's own, if one runs, ends with it), and the sessions
\* that asked move to c: those waiting on b, those sitting on b while it has no login, and those waiting on c.
Moving(b) == pending[b] \cup (IF b \in signedIn THEN {} ELSE {s \in Sessions : on[s] = b})
SignInAs(b, c) ==
    /\ flow[b] = "running"
    /\ c # b
    /\ signedIn' = signedIn \cup {c}
    /\ flow' = [flow EXCEPT ![b] = "none", ![c] = "none"]
    /\ on' = [s \in Sessions |-> IF s \in Moving(b) \cup pending[c] THEN c ELSE on[s]]
    /\ by' = [s \in Sessions |-> IF s \in Moving(b) \cup pending[c] THEN "switch" ELSE by[s]]
    /\ pending' = [pending EXCEPT ![b] = {}, ![c] = {}]
    /\ login' = [login EXCEPT ![c] = c]
    /\ UNCHANGED driver

\* b's sign-in fails, is declined or expires: no login, and the sessions waiting on it stay where they are.
SignInFail(b) ==
    /\ flow[b] = "running"
    /\ flow' = [flow EXCEPT ![b] = "none"]
    /\ pending' = [pending EXCEPT ![b] = {}]
    /\ UNCHANGED <<on, by, signedIn, driver, login>>

\* A prompt starts the session's driver on its account's login, which must be there.
Start(s) ==
    /\ driver[s] = None
    /\ on[s] \in signedIn
    /\ driver' = [driver EXCEPT ![s] = on[s]]
    /\ UNCHANGED <<on, by, signedIn, flow, pending, login>>

\* A driver on an account that is no longer its session's is ended (Supervisor::retire, once no turn is open).
Retire(s) ==
    /\ driver[s] # None
    /\ driver[s] # on[s]
    /\ driver' = [driver EXCEPT ![s] = None]
    /\ UNCHANGED <<on, by, signedIn, flow, pending, login>>

\* /logout of a from a session on it, with no sign-in of a running: a's login is deleted, and every driver on it ended
\* first (Drivers::retireForSignOut). The sessions on a stay there and ask for its sign-in.
EndDrivers(a) == [s \in Sessions |-> IF driver[s] = a THEN None ELSE driver[s]]
Logout(s, a) ==
    /\ on[s] = a
    /\ a \in signedIn
    /\ flow[a] = "none"
    /\ signedIn' = signedIn \ {a}
    /\ driver' = EndDrivers(a)
    /\ by' = [t \in Sessions |-> IF on[t] = a THEN "logout" ELSE by[t]]
    /\ login' = [login EXCEPT ![a] = None]
    /\ UNCHANGED <<on, flow, pending>>

Next ==
    \/ \E s \in Sessions, b \in Accounts : Claim(s, b)
    \/ \E b \in Accounts : SignInOk(b) \/ SignInFail(b)
    \/ \E b, c \in Accounts : SignInAs(b, c)
    \/ \E s \in Sessions : Start(s) \/ Retire(s)
    \/ \E s \in Sessions, a \in Accounts : Logout(s, a)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ on \in [Sessions -> Accounts]
    /\ by \in [Sessions -> {"start", "switch", "logout"}]
    /\ signedIn \subseteq Accounts
    /\ flow \in [Accounts -> {"none", "running"}]
    /\ pending \in [Accounts -> SUBSET Sessions]
    /\ driver \in [Sessions -> Accounts \cup {None}]
    /\ login \in [Accounts -> Accounts \cup {None}]

\* A switch only ever lands a conversation on an account with a saved login: never one whose sign-in failed.
SwitchLandsSignedIn == \A s \in Sessions : by[s] = "switch" => on[s] \in signedIn

\* A session waiting on a sign-in is not on that account yet, and waits only while the sign-in runs.
WaitsWhereItIs == \A a \in Accounts : \A s \in pending[a] : on[s] # a /\ flow[a] = "running"

\* No driver runs on a login that was deleted: what a driver reads is its account's own saved login.
DriverOnSignedIn == \A s \in Sessions : driver[s] # None => driver[s] \in signedIn

\* A saved login is the login of the account it is saved under, and an account is signed in exactly when it has one:
\* whoever signs in, in whichever account's sign-in, no account ever holds another's login.
LoginIsItsAccounts == \A a \in Accounts : (a \in signedIn <=> login[a] # None) /\ login[a] \in {a, None}

\* ---- Reversed witnesses ----

\* Before the fix: the picker moved the conversation to b first (SetAccount), and b's sign-in came after.
ClaimMovesFirst(s, b) ==
    /\ b # on[s]
    /\ on' = [on EXCEPT ![s] = b]
    /\ by' = [by EXCEPT ![s] = "switch"]
    /\ IF b \in signedIn THEN UNCHANGED flow ELSE flow' = [flow EXCEPT ![b] = "running"]
    /\ UNCHANGED <<signedIn, pending, driver, login>>
SwitchBeforeSignInNext ==
    \/ \E s \in Sessions, b \in Accounts : ClaimMovesFirst(s, b)
    \/ \E b \in Accounts : SignInOk(b) \/ SignInFail(b)
    \/ \E s \in Sessions : Start(s) \/ Retire(s)
    \/ \E s \in Sessions, a \in Accounts : Logout(s, a)
SwitchBeforeSignIn == Init /\ [][SwitchBeforeSignInNext]_vars

\* A sign-out that deletes the login but leaves the driver that read it running.
LogoutKeepsDriver(s, a) ==
    /\ on[s] = a
    /\ a \in signedIn
    /\ flow[a] = "none"
    /\ signedIn' = signedIn \ {a}
    /\ by' = [t \in Sessions |-> IF on[t] = a THEN "logout" ELSE by[t]]
    /\ login' = [login EXCEPT ![a] = None]
    /\ UNCHANGED <<on, flow, pending, driver>>
LogoutKeepsDriverNext ==
    \/ \E s \in Sessions, b \in Accounts : Claim(s, b)
    \/ \E b \in Accounts : SignInOk(b) \/ SignInFail(b)
    \/ \E s \in Sessions : Start(s) \/ Retire(s)
    \/ \E s \in Sessions, a \in Accounts : LogoutKeepsDriver(s, a)
LogoutKeepsDriverSpec == Init /\ [][LogoutKeepsDriverNext]_vars

\* A sign-in that keeps whatever login the browser gives under the account it was started for: c's login saved as b's.
SignInAsMisfiled(b, c) ==
    /\ flow[b] = "running"
    /\ c # b
    /\ signedIn' = signedIn \cup {b}
    /\ flow' = [flow EXCEPT ![b] = "none"]
    /\ on' = [s \in Sessions |-> IF s \in pending[b] THEN b ELSE on[s]]
    /\ by' = [s \in Sessions |-> IF s \in pending[b] THEN "switch" ELSE by[s]]
    /\ pending' = [pending EXCEPT ![b] = {}]
    /\ login' = [login EXCEPT ![b] = c]
    /\ UNCHANGED driver
SignInAsMisfiledNext ==
    \/ \E s \in Sessions, b \in Accounts : Claim(s, b)
    \/ \E b \in Accounts : SignInOk(b) \/ SignInFail(b)
    \/ \E b, c \in Accounts : SignInAsMisfiled(b, c)
    \/ \E s \in Sessions : Start(s) \/ Retire(s)
    \/ \E s \in Sessions, a \in Accounts : Logout(s, a)
SignInAsMisfiledSpec == Init /\ [][SignInAsMisfiledNext]_vars

=============================================================================
