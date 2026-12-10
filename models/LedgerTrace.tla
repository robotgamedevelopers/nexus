----------------------------- MODULE LedgerTrace -----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real hub and the AI's  *)
(* real driver supervisor is a behaviour of Ledger.tla. The trace is      *)
(* written by tests/server/ledger_walk.cpp (a seeded random walk: ada     *)
(* sends bo messages; the person sends bo prompts and clears bo's         *)
(* conversation; bo replies, sets its presence,                           *)
(* declares work and releases it, in its turns; time passes; the server   *)
(* starts again over the same store) as LedgerTraceData.tla beside this   *)
(* module. Each record names the step and what the code holds after it:  *)
(* bo's presence, the messages held, waiting and written in a turn, the   *)
(* person's prompts, whether a turn is open, each declaration, the ledger *)
(* (Hub::ledgerView), and whether the step gave bo a return summary, what  *)
(* it named and how many declarations it counted in one line. TraceMatches holds on every state, and the model's     *)
(* invariants are checked on the trace. The model's own record of what it *)
(* owes, gave and dropped is its alone; the code's summaries are bound to *)
(* it here: one is given only when owed in bo's continuing conversation    *)
(* (never a fresh one), one is given whenever so owed with                *)
(* something in flight, and each lists exactly what is in flight besides  *)
(* what its turn gives.                                                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets, TLC, LedgerTraceData

VARIABLES duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn, decls,
          dropped, ledger, owed, summary, truth, missed, spoke, freshGiven, restarts, told, folded, foldedUntold,
          reprinted, owedB, i

Q == INSTANCE Ledger WITH Msgs <- TraceMsgs, Decls <- TraceDecls, MaxPerson <- TracePerson,
                          MaxRestarts <- TraceRestarts, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "send"      -> Q!Send
      [] r.op = "release"   -> Q!Release
      [] r.op = "person"    -> Q!Person
      [] r.op = "open"      -> Q!Open
      [] r.op = "end"       -> Q!End
      [] r.op = "clear"     -> Q!Clear
      [] r.op = "duty"      -> Q!SetDuty
      [] r.op = "declare"   -> Q!Declare
      [] r.op = "undeclare" -> Q!Undeclare
      [] r.op = "until"     -> Q!Until
      [] r.op = "interrupt" -> Q!Interrupt
      [] r.op = "restart"   -> Q!Restart
      [] OTHER              -> FALSE

\* The model's AI is the code's in record r.
Is(r) == /\ duty = r.duty /\ sent = r.sent /\ held = r.held /\ waiting = r.waiting /\ given = r.given /\ lost = {}
         /\ person = r.person /\ turn = r.turn /\ decls = r.decls /\ ledger = r.ledger /\ restarts = r.restarts

TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn, decls,
               dropped, ledger, owed, summary, truth, missed, spoke, freshGiven, restarts, told, folded, foldedUntold,
               reprinted, owedB, i>>

TraceInit == Q!Init /\ i = 1

\* The code's AI in record r, after the step.
Becomes(r) == /\ duty' = r.duty /\ sent' = r.sent /\ held' = r.held /\ waiting' = r.waiting /\ given' = r.given
              /\ lost' = {} /\ person' = r.person /\ turn' = r.turn /\ decls' = r.decls /\ ledger' = r.ledger
              /\ restarts' = r.restarts

\* The code's summary in record r: a turn's opening gives one only when owed in bo's continuing conversation, and
\* always when so owed with something in flight (with nothing in flight, only a restart, an account or a compaction
\* gives one); coming back from off duty answers with one; nothing else gives one; and each lists exactly what is in
\* flight besides what its turn gives: by name, but for the declarations an earlier return summary named, unchanged
\* since, which it counts in one line (r.folded, the count the code's text gives).
Gave(r) ==
    LET now == Q!InFlight(decls', held', waiting') IN
    /\ IF r.op \in {"person", "open"}
       THEN /\ r.gave => Q!Says
            /\ (Q!Says /\ now # {}) => r.gave
       ELSE IF r.op = "duty" THEN r.gave = (duty = "off" /\ r.duty # "off")
       ELSE ~r.gave
    /\ r.gave => /\ r.summary = now \ Q!Owns(folded')
                 /\ r.folded = Cardinality(folded')

\* The declarations whose until time the code's step passed (r.passed: an until time reached, or a long gap): what
\* changed since a summary named it, so the model's choice among them is the code's. The walk has one conversation of
\* bo's: the spec's second (OpenB) is never a step of a trace.
Passed(r) == r.op \in {"until", "interrupt"} => told' = [c \in Q!Convs |-> told[c] \ r.passed]

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ Gave(Trace[i]) /\ Passed(Trace[i]) /\
             i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
NoLoss == Q!NoLoss
NoneWhileOff == Q!NoneWhileOff
PersonAlwaysGoes == Q!PersonAlwaysGoes
AvailableNoSteer == Q!AvailableNoSteer
NeverDroppedSilently == Q!NeverDroppedSilently
LedgerTrue == Q!LedgerTrue
SummaryExact == Q!SummaryExact
SummaryAfterInterruption == Q!SummaryAfterInterruption
OnlyTheAISetsPresence == Q!OnlyTheAISetsPresence
NoneWhenFresh == Q!NoneWhenFresh
FoldOnlyTold == Q!FoldOnlyTold
NoReprint == Q!NoReprint
=============================================================================
