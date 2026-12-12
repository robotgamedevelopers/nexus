--------------------------- MODULE WindowLoginTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the window's account state *)
(* (src/frame_host.cpp, driven by tests/window/window_login_walk.cpp) is a  *)
(* behaviour of WindowLogin.tla with no fault. Each record names a step    *)
(* and the state after it: the server's (the walk's), the window's         *)
(* (FrameHost::loginTrace) and the one action the window sent in it. A     *)
(* step the spec cannot take to that state is a deadlock; the model's      *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam: the walk plays the server (it applies the window's actions as *)
(* Hub::set and Hub::signInAction decide them, and changes sign-ins and    *)
(* flows), the person in the browser, and the link (FakeLink: each state   *)
(* handed over whole, a loss, a cut). What the window holds and sends is   *)
(* FrameHost's.                                                            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, WindowLoginTraceData

VARIABLES acct, need, offer, flows, queue, applied, link, sent, login, claim, owned, sel, picked, out, op, i

W == INSTANCE WindowLogin WITH Accts <- {"a", "b"}, MaxAct <- TraceMaxAct, MaxFlow <- TraceMaxFlow, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "apply"       -> W!Apply
      [] r.op = "signedin"    -> W!SignedIn(r.x)
      [] r.op = "flowends"    -> W!FlowEnds(r.x)
      [] r.op = "othertakes"  -> W!OtherTakes(r.x)
      [] r.op = "signout"     -> W!SignOut(r.x)
      [] r.op = "lost-resend" -> W!Lost("resend")
      [] r.op = "lost-cut"    -> W!Lost("cut")
      [] r.op = "back"        -> W!Back
      [] r.op = "select"      -> W!Start(r.x, TRUE)
      [] r.op = "login"       -> W!Start(r.x, FALSE)
      [] r.op = "card"        -> W!Card
      [] r.op = "pick"        -> W!Pick(r.x)
      [] r.op = "choose"      -> W!Choose(r.x)
      [] OTHER                -> FALSE

Is(r) ==
    /\ acct = r.acct /\ need = r.need /\ offer = r.offer /\ applied = r.applied /\ link = r.link
    /\ login = r.login /\ claim = r.claim /\ owned = r.owned /\ sel = r.sel /\ picked = r.picked /\ out = r.out

IsNext(r) ==
    /\ acct' = r.acct /\ need' = r.need /\ offer' = r.offer /\ applied' = r.applied /\ link' = r.link
    /\ login' = r.login /\ claim' = r.claim /\ owned' = r.owned /\ sel' = r.sel /\ picked' = r.picked /\ out' = r.out

traceVars == <<acct, need, offer, flows, queue, applied, link, sent, login, claim, owned, sel, picked, out, op, i>>

\* The walk's first record is the window's first state (op "init"): of Init's states, the one the walk starts in.
TraceInit == W!Init /\ Is(Trace[1]) /\ i = 2

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ IsNext(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

\* The code's state after record i - 1.
TraceMatches == Is(Trace[i - 1])

TypeOK == W!TypeOK
SwitchOnTruth == W!SwitchOnTruth
OneSwitchInFlight == W!OneSwitchInFlight
FlowLive == W!FlowLive
LostHoldsNothing == W!LostHoldsNothing
SelectionSettles == W!SelectionSettles
PickSettles == W!PickSettles
ChoiceSwitches == W!ChoiceSwitches
=============================================================================
