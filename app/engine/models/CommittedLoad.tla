------------------------------- MODULE CommittedLoad -------------------------------
\* Row 1.16 part 2b: app/engine/committed_definition.{h,cpp}, CommittedDefinitionLoader.
\* Each session has at most one load. A load makes git runs one at a time through the walled runner; each answer lands
\* on the loop and either asks for the next run or finishes the load (one call of `done`). A new load for the session
\* supersedes the one before; forget() drops it. Runs of a superseded or dropped load may still be out: their answers
\* are dropped when they land, and `stale` counts them, with the code's own arithmetic (++ on supersede or forget while
\* a run is out, -- when a stale answer lands, the entry erased at 0).
\*
\* Generations are one counter for every session (next_generation_), as in the code.
EXTENDS Naturals, FiniteSets

CONSTANTS Sessions, MaxGen, MaxRuns, Fault

VARIABLES gen, phase, inflight, runs, stale, outstanding, finishes, started, nextGen, lastFinishStale

vars == <<gen, phase, inflight, runs, stale, outstanding, finishes, started, nextGen, lastFinishStale>>

Phases == {"none", "waiting", "done"}

Init ==
    /\ gen = [s \in Sessions |-> 0]
    /\ phase = [s \in Sessions |-> "none"]
    /\ inflight = [s \in Sessions |-> FALSE]
    /\ runs = [s \in Sessions |-> 0]
    /\ stale = [s \in Sessions |-> 0]
    /\ outstanding = {}
    /\ finishes = [s \in Sessions |-> 0]
    /\ started = [s \in Sessions |-> 0]
    /\ nextGen = 1
    /\ lastFinishStale = FALSE

\* advance(): either a run is submitted (outcome "submit") or the load finishes now ("finish"): the reader has no
\* missing answer, or it refused, or the wall refused the run before it went out.
Advance(s, g, outcome, r, base) ==
    IF outcome = "submit" /\ r < MaxRuns
    THEN /\ inflight' = [inflight EXCEPT ![s] = TRUE]
         /\ runs' = [runs EXCEPT ![s] = r + 1]
         /\ outstanding' = base \cup {<<s, g>>}
         /\ phase' = [phase EXCEPT ![s] = "waiting"]
         /\ UNCHANGED <<finishes, lastFinishStale>>
    ELSE /\ inflight' = [inflight EXCEPT ![s] = FALSE]
         /\ runs' = [runs EXCEPT ![s] = r]
         /\ phase' = [phase EXCEPT ![s] = "done"]
         /\ finishes' = [finishes EXCEPT ![s] = @ + 1]
         /\ lastFinishStale' = FALSE
         /\ outstanding' = base

\* load(s): a new generation; a run of the old load still out becomes stale.
Load(s, outcome) ==
    /\ nextGen <= MaxGen
    /\ stale' = [stale EXCEPT ![s] = IF phase[s] = "waiting" /\ inflight[s] THEN @ + 1 ELSE @]
    /\ gen' = [gen EXCEPT ![s] = nextGen]
    /\ nextGen' = nextGen + 1
    /\ started' = [started EXCEPT ![s] = @ + 1]
    /\ Advance(s, nextGen, outcome, 0, outstanding)

Forget(s) ==
    /\ phase[s] # "none"
    /\ stale' = [stale EXCEPT ![s] = IF phase[s] = "waiting" /\ inflight[s] THEN @ + 1 ELSE @]
    /\ phase' = [phase EXCEPT ![s] = "none"]
    /\ gen' = [gen EXCEPT ![s] = 0]
    /\ inflight' = [inflight EXCEPT ![s] = FALSE]
    /\ runs' = [runs EXCEPT ![s] = 0]
    /\ UNCHANGED <<outstanding, finishes, started, nextGen, lastFinishStale>>

Current(s, g) == phase[s] = "waiting" /\ gen[s] = g

\* An answer lands: the current load's goes on; any other is dropped and uncounted. Fault "stale-finish": a stale
\* answer finishes the session's load anyway; fault "double-finish": the current answer finishes twice.
Land(s, g, outcome) ==
    /\ <<s, g>> \in outstanding
    /\ UNCHANGED started
    /\ IF Current(s, g)
       THEN /\ UNCHANGED <<gen, stale, nextGen>>
            /\ IF Fault = "double-finish" /\ outcome = "finish"
               THEN /\ inflight' = [inflight EXCEPT ![s] = FALSE]
                    /\ phase' = [phase EXCEPT ![s] = "done"]
                    /\ finishes' = [finishes EXCEPT ![s] = @ + 2]
                    /\ lastFinishStale' = FALSE
                    /\ outstanding' = outstanding \ {<<s, g>>}
                    /\ UNCHANGED runs
               ELSE Advance(s, g, outcome, runs[s], outstanding \ {<<s, g>>})
       ELSE /\ outstanding' = outstanding \ {<<s, g>>}
            /\ stale' = [stale EXCEPT ![s] = IF @ > 0 THEN @ - 1 ELSE @]
            /\ IF Fault = "stale-finish" /\ phase[s] = "waiting"
               THEN /\ phase' = [phase EXCEPT ![s] = "done"]
                    /\ inflight' = [inflight EXCEPT ![s] = FALSE]
                    /\ finishes' = [finishes EXCEPT ![s] = @ + 1]
                    /\ lastFinishStale' = TRUE
                    /\ UNCHANGED <<gen, runs, nextGen>>
               ELSE UNCHANGED <<gen, phase, inflight, runs, finishes, nextGen, lastFinishStale>>

Next ==
    \/ \E s \in Sessions, o \in {"submit", "finish"} : Load(s, o)
    \/ \E s \in Sessions : Forget(s)
    \/ \E s \in Sessions, g \in 1..MaxGen, o \in {"submit", "finish"} : Land(s, g, o)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ gen \in [Sessions -> 0..MaxGen]
    /\ phase \in [Sessions -> Phases]
    /\ inflight \in [Sessions -> BOOLEAN]
    /\ runs \in [Sessions -> 0..MaxRuns]
    /\ stale \in [Sessions -> 0..MaxGen]
    /\ outstanding \subseteq (Sessions \X (1..MaxGen))
    /\ nextGen \in 1..(MaxGen + 1)

\* The code's counter is exactly the runs out for loads no longer current.
StaleCounted == \A s \in Sessions :
    stale[s] = Cardinality({o \in outstanding : o[1] = s /\ ~Current(s, o[2])})

\* At most one run of the current load is out, and `inflight` says whether it is.
OneRunAtATime == \A s \in Sessions :
    LET mine == {o \in outstanding : o[1] = s /\ Current(s, o[2])} IN
    /\ Cardinality(mine) <= 1
    /\ (inflight[s] <=> Cardinality(mine) = 1)

\* A load finishes once, and only ever its own (never from a superseded load's answer).
NoStaleFinish == ~lastFinishStale
AtMostOneFinishPerLoad == \A s \in Sessions : finishes[s] <= started[s]

\* Generations only grow: a live load's is below the next one given.
GenerationsFresh == \A s \in Sessions : gen[s] < nextGen
=============================================================================
