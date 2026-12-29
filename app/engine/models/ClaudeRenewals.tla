---------------------------- MODULE ClaudeRenewals ----------------------------
(***************************************************************************)
(* The loop's book of one Claude account's renewals                        *)
(* (app/engine/claude_renewals.cpp) and what waits for them. What a run    *)
(* does is ClaudeRenewal.tla's; here a run only starts and ends with an    *)
(* outcome. v1.0.80's RenewAsked (src/server/login_life.h) is the          *)
(* specification of refused and ended.                                     *)
(*                                                                         *)
(* A refusal is a driver's token refused by the provider; a start is one   *)
(* that found the stored token ended. Each is owed an answer: the token    *)
(* was renewed (released), or the person signs in (asked). A run may end   *)
(* with no answer (the endpoint not reached; "not due", because work runs  *)
(* on the token): what it owed stays owed, and holds only those it is owed *)
(* to. The account's other sessions wait while a run is out or asked for,  *)
(* and no longer (Waits).                                                  *)
(*                                                                         *)
(* Fault names a reversed witness (witnesses/WClaudeRenewals*.cfg):        *)
(*   lost-catch   a refusal that came while a run was out is forgotten     *)
(*   drop-owed    a run without an answer drops what it owed               *)
(*   ask-early    a refused token asks for a sign-in before a renewal      *)
(*   stale        a run's bad answer about a login since replaced believed *)
(*   no-wait      a start goes while a run is out                          *)
(*   hold-all     an answer owed holds every session of the account        *)
(*   look-out     a run a person's look alone wanted asks for a sign-in    *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS MaxAnswers, Fault

VARIABLES
    running, forced,    \* a run is out, and whether a refusal asked for it
    asked, owed,        \* a refusal wants a run: now, or at the minute's pace
    caught,             \* a refusal came while the run was out
    start, startNow,    \* a start waits; no run was tried for it yet, or a person's look wants one
    looked,             \* the run that is out was started for a person's look alone
    replaced,           \* a sign-in was stored while the run was out
    answers,            \* the answers to refusals within the window
    due,                \* the minute has passed: a run may start at its pace
    then,               \* what the last step told the sessions: none, go-on, release, sign-in
    refusals,           \* ghost: refusals owed an answer
    starts,             \* ghost: starts owed an answer
    early,              \* ghost: a sign-in was asked of a login no run found lost
    onEnding,           \* ghost: a start went while a run was out
    lookedOut           \* ghost: a sign-in was asked for by a look alone

vars == <<running, forced, asked, owed, caught, start, startNow, looked, replaced, answers, due, then, refusals, starts,
          early, onEnding, lookedOut>>
book == <<running, forced, asked, owed, caught, start, startNow, looked, replaced, answers, due>>

Init ==
    /\ running = FALSE /\ forced = FALSE /\ asked = FALSE /\ owed = FALSE /\ caught = FALSE /\ start = FALSE
    /\ startNow = FALSE /\ replaced = FALSE /\ answers = 0 /\ due = TRUE /\ then = "none"
    /\ refusals = FALSE /\ starts = FALSE /\ early = FALSE /\ onEnding = FALSE /\ looked = FALSE /\ lookedOut = FALSE

Waits == running \/ asked \/ startNow \/ (Fault = "hold-all" /\ owed)

\* A driver's token is refused (ClaudeRenewals::refused): answered by a run, or, after MaxAnswers answers within the
\* window, the login's end.
Refused ==
    /\ IF asked \/ caught
       THEN /\ refusals' = TRUE /\ then' = "none" /\ early' = early
            /\ UNCHANGED <<asked, owed, caught>>
       ELSE IF answers >= MaxAnswers \/ Fault = "ask-early"
       THEN /\ then' = "sign-in" /\ early' = (early \/ answers < MaxAnswers)
            /\ UNCHANGED <<asked, owed, caught, refusals>>
       ELSE /\ refusals' = TRUE /\ then' = "none" /\ early' = early
            /\ IF running
               THEN caught' = (Fault # "lost-catch") /\ UNCHANGED <<asked, owed>>
               ELSE asked' = TRUE /\ owed' = FALSE /\ caught' = caught
    /\ UNCHANGED <<running, forced, start, startNow, looked, replaced, answers, due, starts, onEnding, lookedOut>>

\* A start finds the stored token ended (ended_token).
EndedToken ==
    /\ start' = TRUE /\ startNow' = (startNow \/ ~start) /\ starts' = TRUE /\ then' = "none"
    /\ UNCHANGED <<running, forced, asked, owed, caught, looked, replaced, answers, due, refusals, early, onEnding, lookedOut>>

\* A person looks at the account's usage and the stored token has ended (look): one run is wanted, and nothing is owed.
Look ==
    /\ startNow' = (startNow \/ ~running) /\ then' = "none"
    /\ UNCHANGED <<running, forced, asked, owed, caught, start, looked, replaced, answers, due, refusals, starts, early, onEnding,
                   lookedOut>>

\* Nobody waits on the account any more (nobody_waits): what was owed is owed no longer.
NobodyWaits ==
    /\ ~running /\ ~asked /\ ~startNow /\ (start \/ owed)
    /\ start' = FALSE /\ owed' = FALSE /\ refusals' = FALSE /\ starts' = FALSE /\ then' = "none"
    /\ UNCHANGED <<running, forced, asked, caught, startNow, looked, replaced, answers, due, early, onEnding, lookedOut>>

\* A start on a token with life left: only while nothing waits.
Start ==
    /\ ~Waits \/ (Fault = "no-wait" /\ running)
    /\ onEnding' = (onEnding \/ running) /\ then' = "none"
    /\ UNCHANGED <<book, refusals, starts, early, lookedOut>>

\* The run starts: at once for a refusal or a start not yet tried, else at the minute's pace (due()). A look's, with no
\* driver on the account and nothing else owed, is the look's alone.
Run ==
    /\ ~running /\ (asked \/ startNow \/ due)
    /\ running' = TRUE /\ forced' = (asked \/ owed) /\ due' = FALSE
    /\ asked' = FALSE /\ owed' = FALSE /\ startNow' = FALSE /\ replaced' = FALSE /\ then' = "none"
    /\ looked' \in IF startNow /\ ~asked /\ ~owed /\ ~start THEN BOOLEAN ELSE {FALSE}
    /\ UNCHANGED <<caught, start, answers, refusals, starts, early, onEnding, lookedOut>>

Minute == ~due /\ due' = TRUE /\ then' = "none"
          /\ UNCHANGED <<running, forced, asked, owed, caught, start, startNow, looked, replaced, answers, refusals, starts,
                         early, onEnding, lookedOut>>
\* The window passes with no answer in it.
Window == answers > 0 /\ answers' = 0 /\ then' = "none"
          /\ UNCHANGED <<running, forced, asked, owed, caught, start, startNow, looked, replaced, due, refusals, starts, early,
                         onEnding, lookedOut>>

\* The run ends: renewed; not due, the stored token live (live); lost (revoked, interrupted, no sign-in stored: bad);
\* or without an answer (deferred, unusable, another email, no settings: none).
End(how) ==
    /\ running
    /\ LET o == IF replaced /\ how # "renewed" /\ Fault # "stale" THEN "live" ELSE how
           over == replaced /\ Fault # "stale"          \* what asked for the run was about the login before
           refusal == forced \/ caught
           again == o = "live" /\ caught /\ ~forced       \* a look that found nothing due: a run of its own
           keeps == (o = "live" /\ ~again /\ (caught \/ (forced /\ ~over))) \/ (o = "none" /\ refusal)
           waited == refusal \/ start
           quiet == looked /\ ~waited /\ Fault # "look-out"     \* the log's alone
       IN /\ running' = FALSE /\ forced' = FALSE /\ caught' = FALSE /\ replaced' = FALSE /\ looked' = FALSE
          /\ answers' = IF o = "renewed" /\ refusal /\ answers < MaxAnswers THEN answers + 1 ELSE answers
          /\ asked' = again
          /\ owed' = (keeps /\ Fault # "drop-owed")
          /\ start' = (o = "none" /\ start) /\ startNow' = (o = "none" /\ startNow)
          /\ then' = CASE o = "renewed" -> "release"
                       [] o = "bad" /\ ~quiet -> "sign-in"
                       [] o = "live" /\ waited /\ ~again /\ ~keeps -> "release"
                       [] OTHER         -> "go-on"
          /\ early' = (early \/ (o = "bad" /\ replaced))
          /\ lookedOut' = (lookedOut \/ (looked /\ ~waited /\ then' = "sign-in"))
          /\ refusals' = ((again \/ keeps) /\ refusals) /\ starts' = (o = "none" /\ starts)
    /\ UNCHANGED <<due, onEnding>>

\* A sign-in is stored (signed_in): everything that waited is released.
SignedIn ==
    /\ replaced' = running /\ asked' = FALSE /\ owed' = FALSE /\ caught' = FALSE /\ start' = FALSE /\ startNow' = FALSE
    /\ answers' = 0 /\ due' = TRUE /\ then' = "release" /\ refusals' = FALSE /\ starts' = FALSE
    /\ UNCHANGED <<running, forced, looked, early, onEnding, lookedOut>>

Ends == \E how \in {"renewed", "live", "bad", "none"} : End(how)
Next == Refused \/ EndedToken \/ Look \/ NobodyWaits \/ Start \/ Run \/ Minute \/ Window \/ SignedIn \/ Ends
\* The loop ticks and runs end.
Turns == WF_vars(Run) /\ WF_vars(Minute) /\ WF_vars(Ends)
Spec == Init /\ [][Next]_vars /\ Turns
\* Besides: a run cannot fail to answer for ever (the endpoint comes back, the work on the token ends).
AnswerSpec == Spec /\ SF_vars(End("renewed") \/ End("bad"))

TypeOK ==
    /\ {running, forced, asked, owed, caught, start, startNow, replaced, due, refusals, starts, early, onEnding,
      looked, lookedOut}
         \subseteq BOOLEAN
    /\ answers \in 0 .. MaxAnswers /\ then \in {"none", "go-on", "release", "sign-in"}
\* What is owed an answer is in the book, and the account's sessions wait for it.
OwedIsKept == (refusals => asked \/ owed \/ caught \/ (running /\ forced)) /\ (starts => start)
NeverAskedEarly == ~early
NeverOnAnEndingToken == ~onEnding
\* A person's look at the usage signs nobody out.
NeverByALook == ~lookedOut
\* The account's other sessions are never held for good, whatever the runs answer.
WaitsEnd == Waits ~> ~Waits
EveryRefusalAnswered == refusals ~> ~refusals
EveryStartAnswered == starts ~> ~starts
=============================================================================
