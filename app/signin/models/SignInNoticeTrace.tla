------------------------- MODULE SignInNoticeTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real sign-in notices *)
(* (app/signin/sign_in_notices.h, as src/frame_host.cpp drives them) is a    *)
(* behaviour of SignInNotice.tla.                                          *)
(*                                                                         *)
(* app/signin/tests/sign_in_notice_walk.cpp drives the code with a seeded random *)
(* walk and writes SignInNoticeTraceData.tla beside this module: one       *)
(* record per step, the state after it: running and acted from the walk's *)
(* world, and notice read from the code.                                   *)
(*                                                                         *)
(* Each record after the first must be one step of SignInNotice's Next    *)
(* from the one before, or no change at all; every property is checked.   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, SignInNoticeTraceData

CONSTANTS Sessions

VARIABLES notice, running, acted, l

N == INSTANCE SignInNotice

specVars == <<notice, running, acted>>
traceVars == <<notice, running, acted, l>>

Is(k) ==
    LET s == Trace[k] IN
    /\ notice = s.notice
    /\ running = s.running
    /\ acted = s.acted

TraceMatches == Is(l)

Becomes(k) ==
    LET s == Trace[k] IN
    /\ notice' = s.notice
    /\ running' = s.running
    /\ acted' = s.acted

TraceInit == l = 1 /\ N!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ N!Next \/ UNCHANGED specVars
    /\ Becomes(l + 1)

Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == N!TypeOK
EndsOnAct == N!EndsOnAct
ProgressWhileRunning == N!ProgressWhileRunning

=============================================================================
