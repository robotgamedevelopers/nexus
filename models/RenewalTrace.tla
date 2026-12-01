---------------------------- MODULE RenewalTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real renewer and access *)
(* (src/server/nexus-claude-auth renew, access, save, write_journal), and *)
(* of an older helper (tests/server/legacy_claude_auth.py), is a behaviour  *)
(* of Renewal.tla with no fault. The trace                                  *)
(* is written by tests/server/renewal_walk.py (a seeded random walk over a  *)
(* fake token endpoint that rotates and ends the login on a reuse, a fake   *)
(* clock, and runs cut at every point) as RenewalTraceData.tla. Each record *)
(* names the step and the state after it, read from the files as they lie: *)
(* the stored grant, its age, the temporary file, the journal (whether it  *)
(* is the stored grant's, its phase, and the grant an older helper's stage  *)
(* holds if not the stored one), the endpoint's live refresh                *)
(* tokens and how often each was presented, the turn, the outcome and       *)
(* whether a run holds the lock. TraceMatches requires the spec's to equal  *)
(* the code's; a step the spec cannot take is a deadlock. The model's       *)
(* invariants are checked on the trace.                                    *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, RenewalTraceData

VARIABLES store, age, tmp, journal, live, ended, minted, presented, again, late, looked, lock, pc, mem, turn, broken, cut,
          out, i

R == INSTANCE Renewal WITH Procs <- {"a", "b"}, MaxGrant <- TraceMaxGrant, Fault <- "none"

ASSUME Len(Trace) >= 1

Run(p, op, r) ==
    CASE op = "lock"          -> R!Lock(p) /\ mem'[p].forced = r.forced
      [] op = "clear"         -> R!ClearStale(p) \/ R!Renewed(p) \/ R!Deferred(p)
      [] op = "done"          -> R!Held(p) \/ R!NotDue(p) \/ R!NeverLeft(p) \/ R!Unusable(p) \/ R!RefusedResend(p)
      [] op = "journal-dir"   -> R!JournalDir(p)
      [] op = "journal"       -> R!Journal(p) \/ R!ReJournal(p)
      [] op = "poison"        -> R!Poison(p)
      [] op = "send"          -> R!Send(p) \/ R!Refuse(p)
      [] op = "reply"         -> R!Reply(p)
      [] op = "lost"          -> R!Lost(p)
      [] op = "store-written" -> R!Write(p) \/ R!Adopt(p)
      [] op = "save"          -> R!Save(p)
      [] op = "revoke"        -> R!Revoked(p)
      [] op = "crash"         -> R!Crash(p)
      [] OTHER                -> FALSE

Step(r) ==
    CASE r.op = "tick"       -> R!Tick
      [] r.op = "access"     -> R!Access
      [] r.op = "turn-start" -> R!TurnStart
      [] r.op = "turn-end"   -> R!TurnEnd
      [] r.op = "sign-in"    -> R!SignIn
      [] r.op = "legacy"     -> R!LegacyRun
      [] OTHER               -> Run(r.proc, r.op, r)

\* The journal as the walk sees it: whether it is the stored grant's, and the grant a stage holds other than it.
Seen(j, s) == [st |-> j.st, mine |-> j.st = "record" /\ j.of = s, phase |-> j.phase,
                 got |-> IF j.got = s THEN 0 ELSE j.got]

\* The state equals the code's record r.
Is(r) ==
    /\ store = r.store /\ age = r.age /\ tmp = r.tmp /\ Seen(journal, store) = r.journal /\ live = r.live
    /\ presented = r.presented /\ turn = r.turn /\ out = r.out /\ (lock # "none") = r.locked

\* The code's state after record i - 1 (none before the first). Each step is also held to its record as it is taken
\* (TraceNext), so that of the spec's choices for one step (a send answered or refused) only the code's goes on.
TraceMatches == i > 1 => Is(Trace[i - 1])

\* Is(r) after a step (written out primed: priming Is(Trace[i]) would prime i too).
IsNext(r) ==
    /\ store' = r.store /\ age' = r.age /\ tmp' = r.tmp /\ Seen(journal', store') = r.journal /\ live' = r.live
    /\ presented' = r.presented /\ turn' = r.turn /\ out' = r.out /\ (lock' # "none") = r.locked

traceVars == <<store, age, tmp, journal, live, ended, minted, presented, again, late, looked, lock, pc, mem, turn, broken,
               cut, out, i>>

\* The walk's first record is its start (op "start"): of Init's states, the one the code starts in.
TraceInit == R!Init /\ Is(Trace[1]) /\ i = 2

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1 /\ IsNext(Trace[i])

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == R!TypeOK
PresentedAtMostTwice == R!PresentedAtMostTwice
OneSendAfterUnknown == R!OneSendAfterUnknown
NeverAfterSuccessor == R!NeverAfterSuccessor
SavedNotOlder == R!SavedNotOlder
NoTurnBroken == R!NoTurnBroken
OneRenewer == R!OneRenewer
RevokedTrue == R!RevokedTrue
HeldOnlyAfterTheWindow == R!HeldOnlyAfterTheWindow
StoreGrows == R!StoreGrows
=============================================================================
