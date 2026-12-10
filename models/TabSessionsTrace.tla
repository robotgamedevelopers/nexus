-------------------------- MODULE TabSessionsTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of one AI's tab and its      *)
(* sessions (src/sync/tab_sessions.h, src/sync/mirror.h) is a behaviour of *)
(* TabSessions.tla. The trace is written by                                *)
(* tests/model/tab_sessions_walk.cpp (a seeded random walk over the real   *)
(* Mirror and Model, and newSession; Command-L's loads too) as          *)
(* TabSessionsTraceData.tla beside this module. Each record names the step *)
(* and the code's state after it. A step is the spec's, by the branch that *)
(* ends in the code's state; a choice the code refused (nopick, nonew)     *)
(* must be one the spec cannot take there. A step that no branch    *)
(* takes is a deadlock.                                                    *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, TabSessionsTraceData

VARIABLES open, nextId, held, shown, want, asked, answered, drop, dropAsked, dropAnswered, dropKeep, deferred, archived, twice, lastMade, doomed, doomedAll, due, typed, opened, newMade, early, openedTwice, gone, back, dropBack, fate, seenMax, ev, l

S == INSTANCE TabSessions WITH MaxId <- TraceMaxId, MaxOpen <- TraceMaxOpen, Bug <- "none", OthersMake <- TRUE

ASSUME Len(Trace) >= 1

stateVars == <<open, nextId, held, shown, want, asked, answered, drop, dropAsked, dropAnswered, dropKeep, deferred, archived, twice, lastMade, doomed, doomedAll, due, typed, opened, newMade, early, openedTwice, gone, back, dropBack, fate, seenMax, ev>>
\* A choice the code refused changes nothing, and ends no page: its fate is "none".
keptVars == <<open, nextId, held, shown, want, asked, answered, drop, dropAsked, dropAnswered, dropKeep, deferred, archived, twice, lastMade, doomed, doomedAll, due, typed, opened, newMade, early, openedTwice, gone, back, dropBack, seenMax, ev>>

Step(r) ==
    CASE r.op = "make"     -> S!Make
      [] r.op = "close"    -> S!Close(r.arg)
      [] r.op = "serve"    -> S!Serve(r.arg = 1)
      [] r.op = "receive"  -> S!Receive
      [] r.op = "new"      -> S!New
      [] r.op = "pick"     -> S!Pick(r.arg)
      [] r.op = "closenew" -> S!CloseNew
      [] r.op = "type"     -> S!Type
      [] r.op = "load"     -> S!Load(r.arg)
      [] r.op = "unarchive" -> S!Unarchive(r.arg)
      [] r.op = "noload"   -> ~ENABLED S!Load(r.arg) /\ UNCHANGED keptVars /\ fate' = "none"
      [] r.op = "nopick"   -> ~ENABLED S!Pick(r.arg) /\ UNCHANGED keptVars /\ fate' = "none"
      [] r.op = "nonew"    -> ~ENABLED S!New /\ UNCHANGED keptVars /\ fate' = "none"
      [] OTHER             -> FALSE

\* The state is the code's in record r.
Is(r) ==
    /\ open = r.open /\ nextId = r.nextId /\ held = r.held /\ shown = r.shown /\ want = r.want
    /\ asked = r.asked /\ answered = r.answered
    /\ drop = r.drop /\ dropAsked = r.dropAsked /\ dropAnswered = r.dropAnswered /\ dropKeep = r.dropKeep /\ deferred = r.deferred
    /\ archived = r.archived /\ twice = r.twice /\ lastMade = r.lastMade /\ doomed = r.doomed
    /\ doomedAll = r.doomedAll
    /\ due = r.due /\ typed = r.typed /\ opened = r.opened /\ newMade = r.newMade /\ early = r.early
    /\ openedTwice = r.openedTwice
    /\ gone = r.gone /\ back = r.back /\ dropBack = r.dropBack /\ fate = r.fate /\ seenMax = r.seenMax

IsNext(r) ==
    /\ open' = r.open /\ nextId' = r.nextId /\ held' = r.held /\ shown' = r.shown /\ want' = r.want
    /\ asked' = r.asked /\ answered' = r.answered
    /\ drop' = r.drop /\ dropAsked' = r.dropAsked /\ dropAnswered' = r.dropAnswered /\ dropKeep' = r.dropKeep /\ deferred' = r.deferred
    /\ archived' = r.archived /\ twice' = r.twice /\ lastMade' = r.lastMade /\ doomed' = r.doomed
    /\ doomedAll' = r.doomedAll
    /\ due' = r.due /\ typed' = r.typed /\ opened' = r.opened /\ newMade' = r.newMade /\ early' = r.early
    /\ openedTwice' = r.openedTwice
    /\ gone' = r.gone /\ back' = r.back /\ dropBack' = r.dropBack /\ fate' = r.fate /\ seenMax' = r.seenMax

TraceMatches == Is(Trace[l])

traceVars == <<open, nextId, held, shown, want, asked, answered, drop, dropAsked, dropAnswered, dropKeep, deferred, archived, twice, lastMade, doomed, doomedAll, due, typed, opened, newMade, early, openedTwice, gone, back, dropBack, fate, seenMax, ev, l>>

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
OneCreateOut == S!OneCreateOut
ShownNotArchived == S!ShownNotArchived
ArchiveOnce == S!ArchiveOnce
OpeningOnPage == S!OpeningOnPage
OpeningOnlyNew == S!OpeningOnlyNew
OpeningOnce == S!OpeningOnce
OpeningFirst == S!OpeningFirst
OpeningSent == S!OpeningSent
LoadShown == S!LoadShown
NoTypedLost == S!NoTypedLost
=============================================================================
