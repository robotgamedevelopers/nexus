-------------------------- MODULE SteerPlaceTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real supervisor is a   *)
(* behaviour of SteerPlace.tla. The trace is written by                    *)
(* tests/server/steer_place_walk.cpp (a seeded random walk: the person     *)
(* sends a prompt, steers a message into the running turn or takes the    *)
(* queue into it with an empty Enter; the driver streams text, ends a      *)
(* block and ends the turn) as SteerPlaceTraceData.tla beside this module. *)
(* Each record names the step and what the supervisor's output made of the *)
(* session after it: whether a turn is open, the pieces streamed, the      *)
(* pieces of the block still growing (Supervisor::gathered) and the        *)
(* stored transcript, entry by entry, as its effects wrote it (each AI    *)
(* entry with whether it goes on the one before, Effect::continues), and  *)
(* whether the block growing goes on it (Supervisor::continuing). The     *)
(* window is the model's alone here (drivers_functional steer_place     *)
(* checks the windows' mirrors), so each step leaves it as it is.         *)
(* TraceMatches holds                                                      *)
(* on every state, and the model's invariants are checked on the trace.    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, SteerPlaceTraceData

VARIABLES turn, pieces, open, log, steers, turns, win, cont, fresh, bs, i

Q == INSTANCE SteerPlace WITH MaxPieces <- TracePieces, MaxSteers <- TraceSteers, MaxTurns <- TraceTurns,
                              Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"  -> Q!Send
      [] r.op = "text"  -> Q!Text
      [] r.op = "end"   -> Q!End
      [] r.op = "steer" -> Q!Steer
      [] r.op = "take"  -> Q!Steer
      [] r.op = "done"  -> Q!Done
      [] OTHER          -> FALSE

\* The model's session is the code's in record r.
Is(r) == turn = r.turn /\ pieces = r.pieces /\ open = r.open /\ log = r.log /\ cont = r.cont

TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<turn, pieces, open, log, steers, turns, win, cont, fresh, bs, i>>

TraceInit == Q!Init /\ i = 1

\* The code's session in record r, after the step.
Becomes(r) == turn' = r.turn /\ pieces' = r.pieces /\ open' = r.open /\ log' = r.log /\ cont' = r.cont

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
Placed == Q!Placed
StoredPlaced == Q!StoredPlaced
EachPieceOnce == Q!EachPieceOnce
OneTextPerBlock == Q!OneTextPerBlock
=============================================================================
