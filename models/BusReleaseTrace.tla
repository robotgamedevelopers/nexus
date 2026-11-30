-------------------------- MODULE BusReleaseTrace --------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one end of a server's bus hooks, run  *)
(* for real (tests/server/bus_release_walk: BusListeners::release and      *)
(* endBusThenServices on fake nova-bus hooks), is a behaviour of           *)
(* BusRelease.tla. The walk writes BusReleaseTraceData.tla: TraceHooks,    *)
(* and Trace, the state after each event in the order it happened, each    *)
(* hook's own (asked to release, released with Redis up or down, exited,   *)
(* hung) recorded from inside the hook.                                    *)
(*                                                                         *)
(* Each record after the first must be one step of BusRelease's Next from  *)
(* the one before. Deadlock checking stays on: a step the spec cannot take *)
(* (the services ended before a hook released, a hook killed while it was *)
(* still releasing) is a deadlock.                                         *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, BusReleaseTraceData

VARIABLES kind, phase, hook, key, redis, hungEver, l

B == INSTANCE BusRelease WITH Hooks <- TraceHooks

specVars == <<kind, phase, hook, key, redis, hungEver>>
traceVars == <<kind, phase, hook, key, redis, hungEver, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ kind = s.kind
    /\ phase = s.phase
    /\ hook = s.hook
    /\ key = s.key
    /\ redis = s.redis
    /\ hungEver = s.hungEver

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ kind' = s.kind
    /\ phase' = s.phase
    /\ hook' = s.hook
    /\ key' = s.key
    /\ redis' = s.redis
    /\ hungEver' = s.hungEver

TraceInit == l = 1 /\ B!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ B!Next
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == B!TypeOK
NextClaimsAtOnce == B!NextClaimsAtOnce
NoHookOutlives == B!NoHookOutlives
\* The trace reaches the server's end.
Ends == l = Len(Trace) => phase = "exited"
=============================================================================
