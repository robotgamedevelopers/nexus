---------------------------- MODULE InstallTrace ----------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real install engine  *)
(* (src/server/install.h Engine) is a behaviour of Install.tla.            *)
(*                                                                         *)
(* tests/server/install_walk drives Engine::run with a seeded random walk  *)
(* over a world of its own (where the server runs, an outside supervisor,  *)
(* work coming and going, a target that passes the confirm or not, whose   *)
(* drivers leave an AI not ready or not, --force or not, a driver idle at *)
(* the swap that the target retires or none, a swap back's answer lost    *)
(* or not, and a                                                          *)
(* handover that swaps, drains or defers as the engine asks) and writes    *)
(* InstallTraceData.tla beside this module: one record per step, the state *)
(* after it. Each record after the first must be one step of Install's     *)
(* Next from the one before, or no change at all (a deadlock otherwise).   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, InstallTraceData

CONSTANTS Fault

VARIABLES pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr, reads,
          halted, breaks, force, adopted, idle, retired, arch, archived, lost, l

I == INSTANCE Install

specVars == <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr,
              reads, halted, breaks, force, adopted, idle, retired, arch, archived, lost>>
traceVars == <<pc, where, build, sup, stale, oldSwaps, draining, work, repair, healthy, forked, cut, result, intr,
               reads, halted, breaks, force, adopted, idle, retired, arch, archived, lost, l>>

Is(k) ==
    LET r == Trace[k] IN
    /\ pc = r.pc /\ where = r.where /\ build = r.build /\ sup = r.sup /\ stale = r.stale /\ oldSwaps = r.oldSwaps
    /\ draining = r.draining /\ work = r.work /\ repair = r.repair
    /\ healthy = r.healthy /\ forked = r.forked /\ cut = r.cut /\ result = r.result
    /\ intr = r.intr /\ reads = r.reads /\ halted = r.halted
    /\ breaks = r.breaks /\ force = r.force /\ adopted = r.adopted /\ idle = r.idle /\ retired = r.retired
    /\ lost = r.lost /\ arch = r.arch /\ archived = r.archived

Becomes(k) ==
    LET r == Trace[k] IN
    /\ pc' = r.pc /\ where' = r.where /\ build' = r.build /\ sup' = r.sup /\ stale' = r.stale
    /\ oldSwaps' = r.oldSwaps /\ draining' = r.draining /\ work' = r.work /\ repair' = r.repair
    /\ healthy' = r.healthy /\ forked' = r.forked /\ cut' = r.cut /\ result' = r.result
    /\ intr' = r.intr /\ reads' = r.reads /\ halted' = r.halted
    /\ breaks' = r.breaks /\ force' = r.force /\ adopted' = r.adopted /\ idle' = r.idle /\ retired' = r.retired
    /\ lost' = r.lost /\ arch' = r.arch /\ archived' = r.archived

TraceMatches == Is(l)

TraceInit == l = 1 /\ I!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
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
