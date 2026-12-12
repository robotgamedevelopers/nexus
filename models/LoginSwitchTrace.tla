--------------------------- MODULE LoginSwitchTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real hub's login       *)
(* switch is a behaviour of LoginSwitch.tla. The trace is written by       *)
(* tests/model/login_switch_walk.cpp (a seeded random walk) as             *)
(* LoginSwitchTraceData.tla beside this module. The walk drives the real   *)
(* sync::Hub (src/sync/hub.cpp: the SignInClaim that names a session and   *)
(* another of its AI's accounts, switchTo, switchSignedIn, dropSwitches,   *)
(* the sign-in desk, the one-chance store of the login, SignOut) over a    *)
(* MemoryStore, for two sessions of one AI with three accounts.            *)
(*                                                                         *)
(* The seams, where the walk plays a part: the sign-in's process (the hub's *)
(* start hook; it prints a made-up login, Hub::signInPrinted, or exits     *)
(* with none, Hub::signInExited); the login files (the hub's SecretKeeper, *)
(* a set). The hub's configured and accountSwitched callbacks drive real  *)
(* supervisors. Start records the account from argv. CloseInput causes a  *)
(* synthetic exit. A turn starts on the actual Send, ends on Done, and   *)
(* can span any number of switches. No vendor process runs.                *)
(*                                                                         *)
(* Each record names the step and the code's state after it: each         *)
(* session's account, the accounts signed in, each account's sign-in       *)
(* running or not, the switches waiting on each account                    *)
(* (Hub::switchesWaiting), and each session's driver. `by` and `login` are *)
(* the spec's own. A step no action of the spec takes to the code's state is a *)
(* deadlock; the model's invariants are checked on the trace.              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, LoginSwitchTraceData

VARIABLES on, by, signedIn, flow, pending, driver, login, learned, active, i

Q == INSTANCE LoginSwitch WITH Accounts <- TraceAccounts, Sessions <- TraceSessions, None <- "none"

ASSUME Len(Trace) >= 1

\* Turn boundaries change only the trace's active flags. Name the local variables
\* here so TLC can assign their next values through UNCHANGED.
SameLoginState == UNCHANGED <<on, by, signedIn, flow, pending, driver, login>>

\* A browser enrollment with an unknown address learns it once. A collision is
\* refused, unlike "as" where the helper already filed under the right account.
\* The registry retains addresses across logout. The walk checks their values.
Action(r) ==
    CASE r.op = "claim"  -> Q!Claim(r.s, r.a)
      [] r.op = "ok"     -> Q!SignInOk(r.a)
      [] r.op = "learn"   -> r.a \notin learned /\ Q!SignInOk(r.a)
      [] r.op = "refuse"  -> r.a \notin learned /\ r.c \in learned /\ Q!SignInFail(r.a)
      [] r.op \in {"fail", "decline"} -> Q!SignInFail(r.a)
      [] r.op = "as"     -> Q!SignInAs(r.a, r.c)
      [] r.op = "start"  -> Q!Start(r.s)
      [] r.op = "retire" -> ~active[r.s] /\ Q!Retire(r.s)
      [] r.op = "turn"   -> ~active[r.s] /\ driver[r.s] # "none" /\ SameLoginState
      [] r.op = "done"   -> active[r.s] /\ SameLoginState
      [] r.op = "logout" -> Q!Logout(r.s, r.a)
      [] OTHER           -> FALSE

Step(r) ==
    /\ learned' = IF r.op = "learn" THEN learned \cup {r.a} ELSE learned
    /\ active' = IF r.op \in {"turn", "done"} THEN [active EXCEPT ![r.s] = (r.op = "turn")] ELSE active
    /\ Action(r)

\* The state after the step is the code's in record r.
Is(r) ==
    /\ active' = r.active /\ learned' = r.learned /\ signedIn' = r.files
    /\ on' = r.on /\ signedIn' = r.signedIn /\ flow' = r.flow /\ pending' = r.pending /\ driver' = r.driver

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
        /\ active = r.active /\ learned = r.learned /\ signedIn = r.files
        /\ on = r.on /\ signedIn = r.signedIn /\ flow = r.flow /\ pending = r.pending /\ driver = r.driver

traceVars == <<on, by, signedIn, flow, pending, driver, login, learned, active, i>>

\* The code's start: each session's account and the accounts signed in are the walk's first state.
TraceInit ==
    /\ Q!Init /\ learned = {} /\ active = [s \in TraceSessions |-> FALSE]
    /\ on = TraceOn /\ signedIn = TraceSignedIn /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* A switch may leave the current turn on the old login. At the next Send
\* (and every Send), the driver actually receiving it must use the selection.
FirstTurnUsesSelection ==
    i > 1 => LET r == Trace[i - 1] IN r.op = "turn" => driver[r.s] = on[r.s]

TypeOK == Q!TypeOK
SwitchLandsSignedIn == Q!SwitchLandsSignedIn
WaitsWhereItIs == Q!WaitsWhereItIs
DriverOnSignedIn == Q!DriverOnSignedIn
LoginIsItsAccounts == Q!LoginIsItsAccounts
=============================================================================
