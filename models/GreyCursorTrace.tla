-------------------------- MODULE GreyCursorTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real state cursor is *)
(* a behaviour of GreyCursor.tla, and that at every step the code's        *)
(* activity, cursor and look are the spec's.                               *)
(*                                                                         *)
(* tests/server/grey_cursor_walk drives the real driver supervisor         *)
(* (Supervisor::shownActivity), sync::cursorFrom and cursorLook with a     *)
(* seeded random walk and writes GreyCursorTraceData.tla beside this       *)
(* module: one record per step, the state after it. Each record after the  *)
(* first must be one step of GreyCursor's Next from the one before, or no  *)
(* change at all; a record whose activity, cursor or look is not the       *)
(* spec's is no step (a deadlock). Every invariant of GreyCursor is        *)
(* checked on the trace.                                                   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, GreyCursorTraceData

VARIABLES open, waiting, cont, limit, errored, starting, heard, link, heardStopped, l

G == INSTANCE GreyCursor

specVars == <<open, waiting, cont, limit, errored, starting, heard, link, heardStopped>>
traceVars == <<open, waiting, cont, limit, errored, starting, heard, link, heardStopped, l>>

\* The record's own state, and the code's activity, cursor and look the spec's for it.
Sound(r) ==
    /\ r.activity = G!ActivityWith("fixed", r.open, r.waiting, r.cont, r.limit, r.errored, r.starting)
    /\ r.cursor = G!CursorOf(r.heard, r.link)
    /\ r.look = G!LookWith("fixed", r.cursor)

Is(k) ==
    LET r == Trace[k] IN
    /\ open = r.open /\ waiting = r.waiting /\ cont = r.cont /\ limit = r.limit /\ errored = r.errored
    /\ starting = r.starting /\ heard = r.heard /\ link = r.link /\ heardStopped = r.heardStopped
    /\ Sound(r)

Becomes(k) ==
    LET r == Trace[k] IN
    /\ open' = r.open /\ waiting' = r.waiting /\ cont' = r.cont /\ limit' = r.limit /\ errored' = r.errored
    /\ starting' = r.starting /\ heard' = r.heard /\ link' = r.link /\ heardStopped' = r.heardStopped
    /\ Sound(r)

TraceMatches == Is(l)

TraceInit == l = 1 /\ G!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ G!NextWith("fixed") \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == G!TypeOK
IdleMeansStopped == G!IdleMeansStopped
GreyMeansStopped == G!GreyMeansStopped
LostIsOutline == G!LostIsOutline
QuietKeepsState == G!QuietKeepsState
QuietKeepsBlue == G!QuietKeepsBlue

=============================================================================
