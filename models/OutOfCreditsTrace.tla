------------------------- MODULE OutOfCreditsTrace -------------------------
(***************************************************************************)
(* Trace validation: TLC checks that one trace of the real out-of-credits  *)
(* path is a behaviour of OutOfCredits.tla, and that at every step the     *)
(* code's cursor look is the spec's.                                       *)
(*                                                                         *)
(* tests/server/credits_walk drives the real driver supervisor             *)
(* (Supervisor with server/credits.h, shownInTranscript), the real hub     *)
(* over it (sync::Hub with sync/credit_checks.h: the check of an account's *)
(* credits at a person's switch, the lookups' results however late, the    *)
(* rotation, the reset times) and the window's cursor (sync::withCredits,  *)
(* cursorFrom, cursorLook) with a seeded random walk and writes            *)
(* OutOfCreditsTraceData.tla beside this module: one record per step, the  *)
(* state after it. Each record after the first must be one step of         *)
(* OutOfCredits' Next from the one before, or no change; a record whose    *)
(* look is not the spec's, or whose bubble's reset time is not the known   *)
(* answer's, is no step (a deadlock). Every invariant of OutOfCredits is   *)
(* checked on the trace. The model limit too: the session's model, the   *)
(* hold a model limit puts on its work, and the server's and the person's *)
(* switch of model that ends it (Hub::switchModelAfterLimit, Hub::set).    *)
(* And a provider's stated wait: turns ended in a rate limit with or      *)
(* without one (waits), and what came during it, kept and sent after it   *)
(* (due: a wake the supervisor keeps, a bus message left in its inbox).   *)
(* And each /usage whose answer waits on its account's lookup (asking).   *)
(***************************************************************************)
EXTENDS Integers, Sequences, TLC, OutOfCreditsTraceData

VARIABLES credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn,
          known, kreset, fresh, watch, shownOn, flying, asking, model, pending, modelOut, waits, due, mailed, checked, l

C == INSTANCE OutOfCredits

specVars == <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn,
              known, kreset, fresh, watch, shownOn, flying, asking, model, pending, modelOut, waits, due, mailed, checked>>
traceVars == <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn,
               known, kreset, fresh, watch, shownOn, flying, asking, model, pending, modelOut, waits, due, mailed, checked,
               l>>

\* The walk writes what the hub knows of each account as a record by account name.
ByAccount(rec) == [a \in C!Accounts |-> rec[a]]

\* The look the hub's bubble and the supervisor's activity give is the spec's, and the bubble drawn from an answer
\* carries that answer's reset time.
Sound(r) ==
    /\ r.shown = (~r.open /\ (r.credits = "out" \/ r.shownOn # "none"))
    /\ r.look = C!LookOf(IF r.shown THEN "out" ELSE "have", r.open, r.errored)
    /\ r.shownOn \in C!Accounts => r.shownReset = r.kreset[r.shownOn]
    /\ r.shownOn = "none" => r.shownReset = "none"

Is(k) ==
    LET r == Trace[k] IN
    /\ credits = r.credits /\ held = r.held /\ open = r.open /\ errored = r.errored /\ bubbles = r.bubbles
    /\ said = r.said /\ sent = r.sent /\ reset = r.reset /\ given = r.given /\ account = r.account
    /\ outOn = r.outOn /\ blockedOn = r.blockedOn
    /\ known = ByAccount(r.known) /\ kreset = ByAccount(r.kreset) /\ fresh = r.fresh /\ watch = r.watch
    /\ shownOn = r.shownOn /\ flying = r.flying /\ asking = r.asking
    /\ model = r.model /\ pending = r.pending /\ modelOut = r.modelOut /\ waits = r.waits /\ due = r.due
    /\ mailed = r.mailed /\ checked = r.checked
    /\ Sound(r)

Becomes(k) ==
    LET r == Trace[k] IN
    /\ credits' = r.credits /\ held' = r.held /\ open' = r.open /\ errored' = r.errored /\ bubbles' = r.bubbles
    /\ said' = r.said /\ sent' = r.sent /\ reset' = r.reset /\ given' = r.given /\ account' = r.account
    /\ outOn' = r.outOn /\ blockedOn' = r.blockedOn
    /\ known' = ByAccount(r.known) /\ kreset' = ByAccount(r.kreset) /\ fresh' = r.fresh /\ watch' = r.watch
    /\ shownOn' = r.shownOn /\ flying' = r.flying /\ asking' = r.asking
    /\ model' = r.model /\ pending' = r.pending /\ modelOut' = r.modelOut /\ waits' = r.waits /\ due' = r.due
    /\ mailed' = r.mailed /\ checked' = r.checked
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
RedWhileOut == C!RedWhileOut
TryingIsBlue == C!TryingIsBlue
RedWhenBroken == C!RedWhenBroken
HeldOnlyWhileOut == C!HeldOnlyWhileOut
NothingSentWhileHeld == C!NothingSentWhileHeld
MailWaitsOut == C!MailWaitsOut
CheckedOnlyWhileOut == C!CheckedOnlyWhileOut
ResetKept == C!ResetKept
HeldWhileAhead == C!HeldWhileAhead
AccountNamed == C!AccountNamed
BlockedOnlyByItsAccount == C!BlockedOnlyByItsAccount
WatchIsAccount == C!WatchIsAccount
BubbleOnItsAccount == C!BubbleOnItsAccount
ShownOnlyWatched == C!ShownOnlyWatched
WatchingTurnShows == C!WatchingTurnShows
ShownIsKnownOut == C!ShownIsKnownOut
NeverOutWithCredits == C!NeverOutWithCredits
NoBubblePastReset == C!NoBubblePastReset
NoReusePastReset == C!NoReusePastReset
FreshOutIsShown == C!FreshOutIsShown
OneBubbleInAll == C!OneBubbleInAll
FreshIsKnown == C!FreshIsKnown
NoAccountOutForModel == C!NoAccountOutForModel
HoldOnItsModel == C!HoldOnItsModel
HeldRunsNothing == C!HeldRunsNothing
AnswerWaitsOnLookup == C!AnswerWaitsOnLookup

=============================================================================
