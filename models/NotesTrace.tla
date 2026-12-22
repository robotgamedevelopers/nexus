------------------------------ MODULE NotesTrace ------------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the server's own notes   *)
(* code (src/sync/notes.h, as Hub::deliverNote, Drivers::serveWakes,       *)
(* Drivers::notesQuery and server/note_store.h call it) is a behaviour of  *)
(* Notes.tla.                                                              *)
(*                                                                         *)
(* tests/server/notes_walk drives it with a seeded random walk and writes  *)
(* NotesTraceData.tla beside this module: one record per step, the state   *)
(* after it. Each record after the first must be one step of Notes' Next   *)
(* from the one before, or no change at all (a deadlock otherwise).        *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, NotesTraceData

CONSTANTS AIs, Wakes, Bug

VARIABLES up, turn, to, pending, file, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle, l

S == INSTANCE Notes

specVars == <<up, turn, to, pending, file, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle>>
traceVars == <<up, turn, to, pending, file, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle, l>>

Is(k) ==
    LET r == Trace[k] IN
    /\ up = r.up /\ turn = r.turn /\ to = r.to /\ pending = r.pending /\ file = r.file /\ receipts = r.receipts
    /\ cancelled = r.cancelled /\ fired = r.fired /\ mid = r.mid /\ taken = r.taken /\ checked = r.checked
    /\ wins = r.wins /\ refusedIdle = FALSE   \* the server refuses no board call for an idle session

Becomes(k) ==
    LET r == Trace[k] IN
    /\ up' = r.up /\ turn' = r.turn /\ to' = r.to /\ pending' = r.pending /\ file' = r.file /\ receipts' = r.receipts
    /\ cancelled' = r.cancelled /\ fired' = r.fired /\ mid' = r.mid /\ taken' = r.taken /\ checked' = r.checked
    /\ wins' = r.wins /\ refusedIdle' = FALSE

TraceMatches == Is(l)

TraceInit == l = 1 /\ S!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ S!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
FiresOnce == S!FiresOnce
NoMidTurn == S!NoMidTurn
Survives == S!Survives
OneTaker == S!OneTaker
IdleAsksAnswered == S!IdleAsksAnswered

=============================================================================
