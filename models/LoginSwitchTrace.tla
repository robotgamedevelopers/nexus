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
(* a map); and the drivers: each session's driver is the walk's, started   *)
(* on its account's login when the hub has it signed in, ended (Retire)    *)
(* once the hub has told the driver layer of the session's new account     *)
(* (Responder::configured), and ended by the sign-out hook before the      *)
(* login goes, as nexus-server wires it (server.cpp signOutWith:           *)
(* Drivers::retireForSignOut, then the login's file removed).              *)
(*                                                                         *)
(* Each record names the step and the code's state after it: each         *)
(* session's account, the accounts signed in, each account's sign-in       *)
(* running or not, the switches waiting on each account                    *)
(* (Hub::switchesWaiting), and each session's driver. `by` and `login` are *)
(* the spec's own. A step no action of the spec takes to the code's state is a *)
(* deadlock; the model's invariants are checked on the trace.              *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, LoginSwitchTraceData

VARIABLES on, by, signedIn, flow, pending, driver, login, i

Q == INSTANCE LoginSwitch WITH Accounts <- TraceAccounts, Sessions <- TraceSessions, None <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "claim"  -> Q!Claim(r.s, r.a)
      [] r.op = "ok"     -> Q!SignInOk(r.a)
      [] r.op = "fail"   -> Q!SignInFail(r.a)
      [] r.op = "as"     -> Q!SignInAs(r.a, r.c)
      [] r.op = "start"  -> Q!Start(r.s)
      [] r.op = "retire" -> Q!Retire(r.s)
      [] r.op = "logout" -> Q!Logout(r.s, r.a)
      [] OTHER           -> FALSE

\* The state after the step is the code's in record r.
Is(r) ==
    /\ on' = r.on /\ signedIn' = r.signedIn /\ flow' = r.flow /\ pending' = r.pending /\ driver' = r.driver

TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
        on = r.on /\ signedIn = r.signedIn /\ flow = r.flow /\ pending = r.pending /\ driver = r.driver

traceVars == <<on, by, signedIn, flow, pending, driver, login, i>>

\* The code's start: each session's account and the accounts signed in are the walk's first state.
TraceInit == Q!Init /\ on = TraceOn /\ signedIn = TraceSignedIn /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
SwitchLandsSignedIn == Q!SwitchLandsSignedIn
WaitsWhereItIs == Q!WaitsWhereItIs
DriverOnSignedIn == Q!DriverOnSignedIn
LoginIsItsAccounts == Q!LoginIsItsAccounts
=============================================================================
