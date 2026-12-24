-------------------------- MODULE PrivateLinkTrace --------------------------
(* Trace validation: one walk of the real PrivateWindow and PrivateServer (app/signin/tests/private_link_walk.cpp) is a
   behaviour of PrivateLink. The walk's transport hands over one frame at a time, so each of its steps is one of the
   model's; after each it records what the code holds: the frames on the way each way (their types, read from their
   heads), whether the window has a state, how many of its actions are unanswered, what it was told of each, whether
   the server has an exchange, and how often it took each action. A step the model cannot take is a deadlock. *)
EXTENDS Naturals, Sequences, FiniteSets, TLC, PrivateLinkTraceData

VARIABLES up, down, wgen, wphase, pend, nums, said, sgen, sphase, taken, cuts, dirty, l

P == INSTANCE PrivateLink WITH MaxActions <- TraceMaxActions, MaxCuts <- TraceMaxCuts, Bug <- "none"

Types(q) == [i \in DOMAIN q |-> q[i].t]

Matches ==
    LET r == Trace[l] IN
    /\ Types(up) = r.up
    /\ Types(down) = r.down
    /\ (wphase = "live") = r.live
    /\ Len(pend) = r.pending
    /\ said = r.said
    /\ (sphase = "live") = r.linked
    /\ \A n \in 1..TraceMaxActions : Cardinality({t \in taken : t.n = n}) = r.taken[n]

Step(r) ==
    CASE r.op = "act"     -> P!Act(r.k)
      [] r.op = "window"  -> P!WinReads
      [] r.op = "server"  -> P!SrvOpen \/ P!SrvKeyed \/ P!SrvAction
      [] r.op = "changed" -> P!Changed
      [] r.op = "state"   -> P!SrvState
      [] r.op = "restart" -> P!ServerRestart
      [] r.op = "lost"    -> P!LinkLost
      [] OTHER            -> FALSE

TraceInit == l = 1 /\ P!Init
TraceNext ==
    \/ l < Len(Trace) /\ l' = l + 1 /\ Step(Trace[l + 1])
    \/ l = Len(Trace) /\ UNCHANGED <<up, down, wgen, wphase, pend, nums, said, sgen, sphase, taken, cuts, dirty, l>>
TraceSpec == TraceInit /\ [][TraceNext]_<<up, down, wgen, wphase, pend, nums, said, sgen, sphase, taken, cuts, dirty, l>>

FlowOnce == P!FlowOnce
FlowInItsOwn == P!FlowInItsOwn
AnsweredIsTaken == P!AnsweredIsTaken
NoneForgotten == P!NoneForgotten
QuietIsAgreed == P!QuietIsAgreed
=============================================================================
