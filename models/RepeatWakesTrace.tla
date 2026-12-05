--------------------------- MODULE RepeatWakesTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the server's own timer   *)
(* code (src/sync/notes.h wakeSchedule, postWake, dueWakes, deliveryId,    *)
(* wakeStep, wakeDelivered, cancelWake, encodeNotes and decodeNotes, as    *)
(* Hub::deliverNote, Drivers::serveWakes, Drivers::notesQuery and          *)
(* server/note_store.h call them) is a behaviour of RepeatWakes.tla.       *)
(*                                                                         *)
(* tests/server/notes_walk, asked for RepeatWakesTraceData.tla, drives it  *)
(* with a seeded random walk: one record per step, the state after it.     *)
(* Each record after the first must be one step of RepeatWakes' NextStep   *)
(* from the one before, or no change at all (a deadlock otherwise).        *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, RepeatWakesTraceData

CONSTANTS Timers, Keys, Periods, Lead, Horizon, Bug

VARIABLES up, now, turn, key, start, period, mem, file, receipts, cancelled, replaced, fired, lastAt, again, mid,
          burst, stale, skipped, late, l

S == INSTANCE RepeatWakes

specVars == <<up, now, turn, key, start, period, mem, file, receipts, cancelled, replaced, fired, lastAt, again, mid,
              burst, stale, skipped, late>>
traceVars == <<specVars, l>>

Is(k) ==
    LET r == Trace[k] IN
    /\ up = r.up /\ now = r.now /\ turn = r.turn /\ key = r.key /\ start = r.start /\ period = r.period
    /\ mem = r.mem /\ file = r.file /\ receipts = r.receipts /\ cancelled = r.cancelled /\ replaced = r.replaced
    /\ fired = r.fired /\ lastAt = r.lastAt /\ again = r.again /\ mid = r.mid /\ burst = r.burst
    /\ stale = r.stale /\ skipped = r.skipped /\ late = r.late

Becomes(k) ==
    LET r == Trace[k] IN
    /\ up' = r.up /\ now' = r.now /\ turn' = r.turn /\ key' = r.key /\ start' = r.start /\ period' = r.period
    /\ mem' = r.mem /\ file' = r.file /\ receipts' = r.receipts /\ cancelled' = r.cancelled
    /\ replaced' = r.replaced /\ fired' = r.fired /\ lastAt' = r.lastAt /\ again' = r.again /\ mid' = r.mid
    /\ burst' = r.burst /\ stale' = r.stale /\ skipped' = r.skipped /\ late' = r.late

TraceMatches == Is(l)

TraceInit == l = 1 /\ S!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ S!NextStep \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
NoMidTurn == S!NoMidTurn
FiresOnce == S!FiresOnce
NoBurst == S!NoBurst
NextInFuture == S!NextInFuture
OnCadence == S!OnCadence
DoneOnlyIfDelivered == S!DoneOnlyIfDelivered
OnePerKey == S!OnePerKey
CancelFinal == S!CancelFinal
Survives == S!Survives
OnePending == S!OnePending

=============================================================================
