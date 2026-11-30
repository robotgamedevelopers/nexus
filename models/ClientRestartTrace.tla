--------------------------- MODULE ClientRestartTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real /restart          *)
(* handshake (nexus::ClientRestart, src/client_restart.h) is a behaviour   *)
(* of ClientRestart.tla. The trace is written by                           *)
(* tests/model/client_restart_walk.cpp (a seeded random walk) as           *)
(* ClientRestartTraceData.tla beside this module. Each record names the    *)
(* step and the state after it: the old window's (ClientRestart's phase,   *)
(* and "spawned" between its spawn and release ports), the new window's,   *)
(* who holds the client home's lock, and whether "R" is in the socket.     *)
(* Each step is the spec's; a step the spec cannot take to the code's      *)
(* state is a deadlock. TraceMatches holds on every state, and the model's *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam: the walk plays the ports (RestartPorts: the new window's      *)
(* process, its socket and the lock, as main.cpp's ports reach the OS),    *)
(* the new window itself (it takes the lock, says "R", ends or hangs) and  *)
(* the clock. RestartChild, claimClientHome and the new window's main.cpp  *)
(* are not run.                                                            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, ClientRestartTraceData

VARIABLES old, new, lock, said, i

Q == INSTANCE ClientRestart

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "spawn"   -> Q!Spawn
      [] r.op = "release" -> Q!Release
      [] r.op = "lock"    -> Q!NewLocks
      [] r.op = "ready"   -> Q!NewReady
      [] r.op = "die"     -> Q!NewDies
      [] r.op = "exit"    -> Q!OldExits
      [] r.op = "fail"    -> Q!OldFails
      [] r.op = "kill"    -> Q!OldKills
      [] r.op = "reclaim" -> Q!OldReclaims
      [] OTHER            -> FALSE

\* The state is the code's in record r.
Is(r) == old = r.old /\ new = r.new /\ lock = r.lock /\ said = r.said

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<old, new, lock, said, i>>

TraceInit == Q!Init /\ i = 1

\* The spec's step to the code's state: a step the spec cannot take there is a deadlock.
TraceNext ==
    /\ i <= Len(Trace) /\ Step(Trace[i])
    /\ old' = Trace[i].old /\ new' = Trace[i].new /\ lock' = Trace[i].lock /\ said' = Trace[i].said
    /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
TraceDone == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ TraceDone]_traceVars

TypeOK == Q!TypeOK
AlwaysAWindow == Q!AlwaysAWindow
OneWriter == Q!OneWriter
ReclaimAfterEnd == Q!ReclaimAfterEnd
=============================================================================
