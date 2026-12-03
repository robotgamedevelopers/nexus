--------------------------- MODULE PeerTalkTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real supervisor is a   *)
(* behaviour of PeerTalk.tla. The trace is written by                      *)
(* tests/server/peer_talk_walk.cpp (a seeded random walk: the person, the  *)
(* other AIs and a goal send prompts; the driver streams text, reports     *)
(* tool lines and ends turns; the person and the other AIs write into the  *)
(* running turn) as PeerTalkTraceData.tla beside this module. Each record  *)
(* names the step and what the supervisor made of the session after it:   *)
(* whether a turn is open, the open turn's mark (Supervisor::peerTurn) and *)
(* the transcript its effects wrote, each entry's kind and peer mark. The  *)
(* model's knowledge of each entry (the origin of its turn, whether the    *)
(* person had written into it) is the model's own: the code's marks must  *)
(* be the ones the model gives. The window's fold over the marks is        *)
(* checked by the model (FoldKeepsShown) and window_functional_peer_talk,  *)
(* not here: the trace's transcripts are long.                             *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, PeerTalkTraceData

VARIABLES waiting, open, marked, joined, log, i

Q == INSTANCE PeerTalk WITH MaxEntries <- TraceEntries, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "person" -> Q!Admit("person")
      [] r.op = "peer"   -> Q!Admit("peer")
      [] r.op = "goal"   -> Q!Admit("system")
      [] r.op = "text"   -> Q!Out("ai")
      [] r.op = "tool"   -> Q!Out("tool")
      [] r.op = "steer"  -> Q!SteerPerson
      [] r.op = "psteer" -> Q!SteerPeer
      [] r.op = "done"   -> Q!Done
      [] OTHER           -> FALSE

\* What the code stores of the model's transcript: each entry's kind and mark.
Stored(l) == [j \in 1..Len(l) |-> [k |-> l[j].k, peer |-> l[j].peer]]

\* The model's session is the code's in record r.
Is(r) == (open # "none") = r.open /\ marked = r.marked /\ Stored(log) = r.log

TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<waiting, open, marked, joined, log, i>>

TraceInit == Q!Init /\ i = 1

\* The code's session in record r, after the step.
Becomes(r) == (open' # "none") = r.open /\ marked' = r.marked /\ Stored(log') = r.log

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
PersonNeverPeer == Q!PersonNeverPeer
PersonTurnNeverPeer == Q!PersonTurnNeverPeer
JoinedIsPerson == Q!JoinedIsPerson
Surfaces == Q!Surfaces
PeerFolded == Q!PeerFolded
=============================================================================
