---------------------------- MODULE MergeTrace -----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real hub carrying out *)
(* /merge and /close all (src/sync/hub_merge.cpp over src/sync/merge.h    *)
(* Run, a store in memory, the AI the walk's own) is a behaviour of       *)
(* Merge.tla. The trace is written by tests/sync/merge_walk.cpp (a seeded *)
(* random walk: the person types the command; sessions' turns end and     *)
(* begin; the person archives a session, loads one back or sends to the *)
(* new one; another AI's message is held; the hub                       *)
(* serves its merges; the summary pass answers or goes down; the server   *)
(* restarts, a new hub over the same store; merges follow one another) as *)
(* MergeTraceData.tla beside this module. Each record names the step and  *)
(* what the code holds after it: the phase (the hub's), the sessions busy *)
(* (a turn the store holds as running) and archived (the store's), the    *)
(* passes and the opening the AI was sent, and whether the new session    *)
(* was sent anything before its opening. TraceMatches holds on every      *)
(* state, and the model's invariants are checked on the trace.            *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, MergeTraceData

VARIABLES fresh, phase, busy, archived, passes, opened, early, back, heldIn, heldMade, mails, movedFrom, crashed,
          madeArchived, pending, cleared, passArchived, stopped, kept, told, begins, restarts, merges, i

Q == INSTANCE Merge WITH N <- TraceN, MaxBegins <- TraceBegins, MaxRestarts <- TraceRestarts,
                         MaxMerges <- TraceMerges, Fault <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "start"    -> Q!Start
      [] r.op = "end"      -> Q!End(r.s)
      [] r.op = "begin"    -> Q!Begin(r.s)
      [] r.op = "gone"     -> Q!Gone(r.s)
      [] r.op = "loadback" -> Q!LoadBack(r.s)
      [] r.op = "mail"     -> Q!MailHeld
      [] r.op = "crashmove" -> Q!CrashMove
      [] r.op = "archivenew" -> Q!ArchiveNew
      [] r.op = "loadnew"  -> Q!LoadNew
      [] r.op = "clear"    -> Q!ClearMerge
      [] r.op = "archivepass" -> Q!ArchivePass
      [] r.op = "hold"     -> Q!Hold
      [] r.op = "tick"     -> Q!Tick
      [] r.op = "opened"   -> Q!Opened
      [] r.op = "fail"     -> Q!Fail
      [] r.op = "restart"  -> Q!Restart
      [] r.op = "again"    -> Q!Again
      [] OTHER             -> FALSE

\* The model's merge is the code's in record r.
Is(r) == /\ fresh = r.fresh /\ phase = r.phase /\ busy = r.busy /\ archived = r.archived /\ passes = r.passes
         /\ opened = r.opened /\ early = r.early /\ back = r.back /\ heldIn = r.heldIn /\ heldMade = r.heldMade
         /\ madeArchived = r.madeArchived

TraceMatches == i > 1 => Is(Trace[i - 1])

traceVars == <<fresh, phase, busy, archived, passes, opened, early, back, heldIn, heldMade, mails, movedFrom, crashed,
               madeArchived, pending, cleared, passArchived, stopped, kept, told, begins, restarts, merges, i>>

TraceInit == Q!Init /\ fresh = TraceFresh /\ busy = TraceBusy /\ i = 1

Becomes(r) == /\ fresh' = r.fresh /\ phase' = r.phase /\ busy' = r.busy /\ archived' = r.archived
              /\ passes' = r.passes /\ opened' = r.opened /\ early' = r.early /\ back' = r.back /\ heldIn' = r.heldIn
              /\ heldMade' = r.heldMade /\ madeArchived' = r.madeArchived

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ Becomes(Trace[i]) /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
StoppedBeforeArchived == Q!StoppedBeforeArchived
\* The hub's pass leaves no session at work in the merge: as Merge.tla BusyNeverWaited, over the trace's steps.
BusyNeverWaited == [][(Q!Start \/ Q!Tick) => busy' \subseteq back']_traceVars
CompactAfterAll == Q!CompactAfterAll
OnePass == Q!OnePass
NoPassForCloseAll == Q!NoPassForCloseAll
OpenedOnlyDone == Q!OpenedOnlyDone
NoTurnBeforeOpening == Q!NoTurnBeforeOpening
FailedRestored == Q!FailedRestored
PassArchivedRevivesNothing == Q!PassArchivedRevivesNothing
LoadedBackStays == Q!LoadedBackStays
MailKept == Q!MailKept
NoDoubleMail == Q!NoDoubleMail
FailedGivesBack == Q!FailedGivesBack
=============================================================================
