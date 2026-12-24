--------------------------- MODULE WindowClaimTrace ---------------------------
\* One walk of the real ServerSyncs (WindowClaimTraceData.tla, written by app/sync/tests/window_claim_walk) as a
\* behaviour of WindowClaim.tla. What a ServerSync remembers (mem) and the record (rec) are the model's own to find.
EXTENDS Naturals, Sequences, WindowClaimTraceData

VARIABLES live, holder, said, mem, rec, ran, at

C == INSTANCE WindowClaim WITH Links <- TraceLinks, Cmds <- TraceCmds, Fault <- "none"

Is(k) == live = Trace[k].live /\ holder = Trace[k].holder /\ said = Trace[k].said /\ ran = Trace[k].ran
Becomes(k) == live' = Trace[k].live /\ holder' = Trace[k].holder /\ said' = Trace[k].said /\ ran' = Trace[k].ran

TraceInit == at = 1 /\ C!Init /\ Is(1)
TraceNext == at < Len(Trace) /\ at' = at + 1 /\ C!Next /\ Becomes(at + 1)
Done == at = Len(Trace) /\ UNCHANGED <<live, holder, said, mem, rec, ran, at>>
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_<<live, holder, said, mem, rec, ran, at>>

AtMostOnce == C!AtMostOnce
=============================================================================
