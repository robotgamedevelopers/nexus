------------------------- MODULE OutOfCreditsTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real out-of-credits  *)
(* path is a behaviour of OutOfCredits.tla, and that at every step the     *)
(* code's cursor look is the spec's.                                       *)
(*                                                                         *)
(* tests/server/credits_walk drives the real driver supervisor             *)
(* (Supervisor with server/credits.h, shownInTranscript) and the window's  *)
(* cursor (sync::withCredits, cursorFrom, cursorLook) with a seeded random *)
(* walk and writes OutOfCreditsTraceData.tla beside this module: one       *)
(* record per step, the state after it. Each record after the first must   *)
(* be one step of OutOfCredits' Next from the one before, or no change; a  *)
(* record whose look is not the spec's is no step (a deadlock). Every      *)
(* invariant of OutOfCredits is checked on the trace.                      *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, OutOfCreditsTraceData

VARIABLES credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, l

C == INSTANCE OutOfCredits

specVars == <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>
traceVars == <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, l>>

Sound(r) == r.look = C!LookOf(r.credits, r.open, r.errored)

Is(k) ==
    LET r == Trace[k] IN
    /\ credits = r.credits /\ held = r.held /\ open = r.open /\ errored = r.errored /\ bubbles = r.bubbles
    /\ said = r.said /\ sent = r.sent /\ reset = r.reset /\ given = r.given /\ account = r.account
    /\ outOn = r.outOn /\ blockedOn = r.blockedOn /\ waits = r.waits
    /\ Sound(r)

Becomes(k) ==
    LET r == Trace[k] IN
    /\ credits' = r.credits /\ held' = r.held /\ open' = r.open /\ errored' = r.errored /\ bubbles' = r.bubbles
    /\ said' = r.said /\ sent' = r.sent /\ reset' = r.reset /\ given' = r.given /\ account' = r.account
    /\ outOn' = r.outOn /\ blockedOn' = r.blockedOn /\ waits' = r.waits
    /\ Sound(r)

TraceMatches == Is(l)

TraceInit == l = 1 /\ C!Init /\ Is(1)

TraceNext ==
    /\ l < Len(Trace)
    /\ l' = l + 1
    /\ C!NextWith("fixed") \/ UNCHANGED specVars
    /\ Becomes(l + 1)

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == l = Len(Trace) /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == C!TypeOK
OneBubble == C!OneBubble
BubbleOnlyWhileOut == C!BubbleOnlyWhileOut
NothingSaidWhileOut == C!NothingSaidWhileOut
PulseWhileChecking == C!PulseWhileChecking
RedWhileOut == C!RedWhileOut
HeldOnlyWhileOut == C!HeldOnlyWhileOut
NothingSentWhileHeld == C!NothingSentWhileHeld
ResetKept == C!ResetKept
HeldWhileAhead == C!HeldWhileAhead
AccountNamed == C!AccountNamed
BlockedOnlyByItsAccount == C!BlockedOnlyByItsAccount

=============================================================================
