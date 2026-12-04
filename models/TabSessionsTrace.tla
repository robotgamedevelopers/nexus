-------------------------- MODULE TabSessionsTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of one AI's tab and its      *)
(* sessions (src/sync/tab_sessions.h, src/sync/mirror.h) is a behaviour of *)
(* TabSessions.tla. The trace is written by                                *)
(* tests/model/tab_sessions_walk.cpp (a seeded random walk over the real   *)
(* Mirror and Model, and newSession) as                                   *)
(* TabSessionsTraceData.tla beside this module (with archives, reopens   *)
(* and their answers, Command-L). Each record names the step *)
(* and the code's state after it. A step is the spec's, by the branch that *)
(* ends in the code's state; a choice the code refused (nopick, nonew)     *)
(* must be one the spec cannot take there. A step that no branch    *)
(* takes is a deadlock.                                                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, TabSessionsTraceData

VARIABLES open, nextId, held, shown, want, asked, answered, gone, back, askedBack, ev, l

S == INSTANCE TabSessions WITH MaxId <- TraceMaxId, MaxOpen <- TraceMaxOpen, Bug <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "make"     -> S!Make
      [] r.op = "close"    -> S!Close(r.arg)
      [] r.op = "serve"    -> S!Serve(r.arg = 1)
      [] r.op = "serveback" -> S!ServeBack(r.arg = 1)
      [] r.op = "unarchive" -> S!Unarchive(r.arg)
      [] r.op = "reopen"   -> S!Reopen(r.arg)
      [] r.op = "receive"  -> S!Receive
      [] r.op = "new"      -> S!New
      [] r.op = "pick"     -> S!Pick(r.arg)
      [] r.op = "nopick"   -> ~ENABLED S!Pick(r.arg) /\ UNCHANGED <<open, nextId, held, shown, want, asked, answered, gone, back, askedBack, ev>>
      [] r.op = "nonew"    -> ~ENABLED S!New /\ UNCHANGED <<open, nextId, held, shown, want, asked, answered, gone, back, askedBack, ev>>
      [] OTHER             -> FALSE

\* The state is the code's in record r.
Is(r) ==
    /\ open = r.open /\ nextId = r.nextId /\ held = r.held /\ shown = r.shown /\ want = r.want
    /\ asked = r.asked /\ answered = r.answered /\ gone = r.gone /\ back = r.back /\ askedBack = r.askedBack

IsNext(r) ==
    /\ open' = r.open /\ nextId' = r.nextId /\ held' = r.held /\ shown' = r.shown /\ want' = r.want
    /\ asked' = r.asked /\ answered' = r.answered /\ gone' = r.gone /\ back' = r.back /\ askedBack' = r.askedBack

TraceMatches == Is(Trace[l])

traceVars == <<open, nextId, held, shown, want, asked, answered, gone, back, askedBack, ev, l>>

TraceInit == S!Init /\ l = 1

TraceNext == l < Len(Trace) /\ Step(Trace[l + 1]) /\ IsNext(Trace[l + 1]) /\ l' = l + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == S!TypeOK
ShowsHeld == S!ShowsHeld
NoStaleWait == S!NoStaleWait
NewIsShown == S!NewIsShown
ChoiceStays == S!ChoiceStays
WaitEnds == S!WaitEnds
ReopenShown == S!ReopenShown
=============================================================================
