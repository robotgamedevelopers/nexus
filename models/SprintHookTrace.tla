---------------------------- MODULE SprintHookTrace ----------------------------
(* Trace validation: TLC checks that one trace of nexus_sprint's helper (tools/sprint/main.go call), driven by a seeded
   random walk against a nova-sprint that keeps one AI's row as nova-sprint does (tools/sprint/walk_test.go,
   TestTraceWalk), is a behaviour of SprintHook.tla with no fault.

   The walk writes SprintHookTraceData.tla beside this module: TraceMaxBus, the most restarts it made, and Trace, one
   record per step, the state after it: bus, the row's role and session as nova-sprint holds them, whether the new bus
   hook has yet to claim the name (claiming), and the step (op, asked and out, the helper's exit status as ok or
   refused; a rehook step is tools/sprint/rehook.go, run as the server runs it at the claim). Each record after the
   first must be one step of the spec's Next from the one before; a helper that hooks the AI in on its own changes the
   row on a step that is not the AI's hook, which the spec cannot take (the walk's faulty mode, autohook, does, and TLC
   rejects it); a server that runs no rehook at the claim leaves a hooked row stale on a rehook step, which the spec
   cannot take either (the faulty mode norehook), and so does a rehook that is not run again after losing to another
   row's write (the faulty mode once). The walk's inbox never refuses a delivery (refused and held stay
   FALSE): the hold at a refused inbox's claim is the server's (src/server/bus_listener.h BusClaimGate), checked by its
   unit tests (bus_sprint_test claimgate) and bus_listener_functional. *)
EXTENDS Naturals, Sequences, SprintHookTraceData

VARIABLES bus, row, last, claiming, refused, held, l

D == INSTANCE SprintHook WITH MaxRestarts <- TraceMaxBus, Fault <- "none"

specVars == <<bus, row, last, claiming, refused, held>>
traceVars == <<bus, row, last, claiming, refused, held, l>>

Is(k) ==
    LET t == Trace[k] IN
    /\ bus = t.bus
    /\ row = [role |-> t.role, session |-> t.session]
    /\ last = [op |-> t.op, asked |-> t.asked, out |-> t.out]
    /\ claiming = t.claiming
    /\ refused = FALSE
    /\ held = FALSE

TraceMatches == Is(l)

Becomes(k) ==
    LET t == Trace[k] IN
    /\ bus' = t.bus
    /\ row' = [role |-> t.role, session |-> t.session]
    /\ last' = [op |-> t.op, asked |-> t.asked, out |-> t.out]
    /\ claiming' = t.claiming
    /\ refused' = FALSE
    /\ held' = FALSE

TraceInit == l = 1 /\ D!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ D!Next
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == D!TypeOK
OnlyTheAIHooks == D!OnlyTheAIHooks
RoleAsked == D!RoleAsked
UnhookStays == D!UnhookStays
ReadsChangeNothing == D!ReadsChangeNothing
HookSurvivesRestart == D!HookSurvivesRestart
RehookOnlyOnLiveHook == D!RehookOnlyOnLiveHook
=============================================================================
