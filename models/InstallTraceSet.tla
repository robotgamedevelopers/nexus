---------------------------- MODULE InstallTraceSet ----------------------------
(***************************************************************************)
(* Trace validation of many traces in one TLC run: each trace of the real  *)
(* install engine that InstallTraceSetData.tla holds (Traces, one per walk *)
(* tlc.cmake ran for the test's SEEDS) is checked as InstallTrace.tla      *)
(* checks one. The initial state picks a trace, t, and holds it; seed      *)
(* names it (Seeds[t]: the walk's seed, and ":fault" for a faulty walk),   *)
(* so a trace that is not a behaviour of Install.tla is named in TLC's     *)
(* error trace. The traces share no state: every state carries its t.     *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, InstallTraceSetData

CONSTANTS Fault

VARIABLES pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr, reads,
          halted, breaks, force, adopted, idle, retired, arch, archived, lost, l, t, seed

\* The trace this behaviour follows.
Trace == Traces[t]

I == INSTANCE Install

specVars == <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr,
              reads, halted, breaks, force, adopted, idle, retired, arch, archived, lost>>
traceVars == <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr,
               reads, halted, breaks, force, adopted, idle, retired, arch, archived, lost, l, t, seed>>

Is(k) ==
    LET r == Trace[k] IN
    /\ pc = r.pc /\ where = r.where /\ build = r.build /\ sup = r.sup /\ stale = r.stale /\ oldSwaps = r.oldSwaps
    /\ draining = r.draining /\ work = r.work /\ repair = r.repair
    /\ healthy = r.healthy /\ forked = r.forked /\ cut = r.cut /\ result = r.result
    /\ intr = r.intr /\ reads = r.reads /\ halted = r.halted
    /\ breaks = r.breaks /\ force = r.force /\ adopted = r.adopted /\ idle = r.idle /\ retired = r.retired /\ arch = r.arch /\ archived = r.archived
    /\ lost = r.lost

Becomes(k) ==
    LET r == Trace[k] IN
    /\ pc' = r.pc /\ where' = r.where /\ build' = r.build /\ sup' = r.sup /\ stale' = r.stale
    /\ oldSwaps' = r.oldSwaps /\ draining' = r.draining /\ work' = r.work /\ repair' = r.repair
    /\ healthy' = r.healthy /\ forked' = r.forked /\ cut' = r.cut /\ result' = r.result
    /\ intr' = r.intr /\ reads' = r.reads /\ halted' = r.halted
    /\ breaks' = r.breaks /\ force' = r.force /\ adopted' = r.adopted /\ idle' = r.idle /\ retired' = r.retired /\ arch' = r.arch /\ archived' = r.archived
    /\ lost' = r.lost

TraceMatches == Is(l)

TraceInit == t \in 1..Len(Traces) /\ seed = Seeds[t] /\ l = 1 /\ I!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ UNCHANGED <<t, seed>>
    /\ I!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == I!TypeOK
NeverForks == I!NeverForks
NeverCutsWork == I!NeverCutsWork
OkIsConfirmed == I!OkIsConfirmed
HealthyInstalls == I!HealthyInstalls
BrokenNeverKept == I!BrokenNeverKept
NeverHalts == I!NeverHalts
InterruptNeverSwaps == I!InterruptNeverSwaps

=============================================================================
