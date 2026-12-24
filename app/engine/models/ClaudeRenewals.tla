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
(* works (released), or the person signs in (asked). A run may end with no *)
(* answer (the endpoint not reached): what it owed stays owed.             *)
(*                                                                         *)
(* Fault names a reversed witness (witnesses/WClaudeRenewals*.cfg):        *)
(*   lost-catch   a refusal that came while a run was out is forgotten     *)
(*   drop-owed    a run without an answer drops what it owed               *)
(*   ask-early    a refused token asks for a sign-in before a renewal      *)
(*   stale        a run's bad answer about a login since replaced believed *)
(*   no-wait      a start goes while a run is out                          *)
(***************************************************************************)
EXTENDS Integers

CONSTANTS MaxAnswers, Fault

VARIABLES
    running, forced,    \* a run is out, and whether a refusal asked for it
    asked, owed,        \* a refusal wants a run: now, or at the minute's pace
    caught,             \* a refusal came while the run was out
    start, startNow,    \* a start waits; no run was tried for it yet
    replaced,           \* a sign-in was stored while the run was out
    answers,            \* the answers to refusals within the window
    due,                \* the minute has passed: a run may start at its pace
    then,               \* what the last step told the sessions: none, go-on, release, sign-in
    refusals,           \* ghost: refusals owed an answer
    starts,             \* ghost: starts owed an answer
    early,              \* ghost: a sign-in was asked of a login no run found lost
    onEnding            \* ghost: a start went while a run was out

vars == <<running, forced, asked, owed, caught, start, startNow, replaced, answers, due, then, refusals, starts,
          early, onEnding>>
book == <<running, forced, asked, owed, caught, start, startNow, replaced, answers, due>>

Init ==
    /\ running = FALSE /\ forced = FALSE /\ asked = FALSE /\ owed = FALSE /\ caught = FALSE /\ start = FALSE
    /\ startNow = FALSE /\ replaced = FALSE /\ answers = 0 /\ due = TRUE /\ then = "none"
    /\ refusals = FALSE /\ starts = FALSE /\ early = FALSE /\ onEnding = FALSE

Waits == running \/ asked \/ owed \/ caught \/ start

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
    /\ UNCHANGED <<running, forced, start, startNow, replaced, answers, due, starts, onEnding>>

\* A start finds the stored token ended (ended_token). It is asked only when nothing waits already.
EndedToken ==
    /\ ~Waits /\ start' = TRUE /\ startNow' = TRUE /\ starts' = TRUE /\ then' = "none"
    /\ UNCHANGED <<running, forced, asked, owed, caught, replaced, answers, due, refusals, early, onEnding>>

\* A start on a token with life left: only while nothing waits.
Start ==
    /\ ~Waits \/ (Fault = "no-wait" /\ running)
    /\ onEnding' = (onEnding \/ running) /\ then' = "none"
    /\ UNCHANGED <<book, refusals, starts, early>>

\* The run starts: at once for a refusal or a start not yet tried, else at the minute's pace (due()).
Run ==
    /\ ~running /\ (asked \/ startNow \/ due)
    /\ running' = TRUE /\ forced' = (asked \/ owed) /\ due' = FALSE
    /\ asked' = FALSE /\ owed' = FALSE /\ startNow' = FALSE /\ replaced' = FALSE /\ then' = "none"
    /\ UNCHANGED <<caught, start, answers, refusals, starts, early, onEnding>>

Minute == ~due /\ due' = TRUE /\ then' = "none"
          /\ UNCHANGED <<running, forced, asked, owed, caught, start, startNow, replaced, answers, refusals, starts, early,
                         onEnding>>
\* The window passes with no answer in it.
Window == answers > 0 /\ answers' = 0 /\ then' = "none"
          /\ UNCHANGED <<running, forced, asked, owed, caught, start, startNow, replaced, due, refusals, starts, early,
                         onEnding>>

\* The run ends: good (renewed, or the stored token is live), bad (revoked, interrupted, no sign-in stored) or without
\* an answer (deferred, unusable, no settings).
End(how, renewed) ==
    /\ running
    /\ LET o == IF replaced /\ ~renewed /\ Fault # "stale" THEN "good" ELSE how
           refusal == forced \/ caught
           waited == refusal \/ start
       IN /\ running' = FALSE /\ forced' = FALSE /\ caught' = FALSE /\ replaced' = FALSE
          /\ answers' = IF o = "good" /\ refusal /\ answers < MaxAnswers THEN answers + 1 ELSE answers
          /\ owed' = (o = "none" /\ refusal /\ Fault # "drop-owed")
          /\ start' = (o = "none" /\ start)
          /\ then' = CASE o = "good" -> IF waited \/ renewed THEN "release" ELSE "go-on"
                       [] o = "bad"  -> "sign-in"
                       [] OTHER      -> IF waited THEN "none" ELSE "go-on"
          /\ early' = (early \/ (o = "bad" /\ replaced))
          /\ refusals' = (o = "none" /\ refusals) /\ starts' = (o = "none" /\ starts)
    /\ UNCHANGED <<asked, startNow, due, onEnding>>

\* A sign-in is stored (signed_in): everything that waited is released.
SignedIn ==
    /\ replaced' = running /\ asked' = FALSE /\ owed' = FALSE /\ caught' = FALSE /\ start' = FALSE /\ startNow' = FALSE
    /\ answers' = 0 /\ due' = TRUE /\ then' = "release" /\ refusals' = FALSE /\ starts' = FALSE
    /\ UNCHANGED <<running, forced, early, onEnding>>

Next == Refused \/ EndedToken \/ Start \/ Run \/ Minute \/ Window \/ SignedIn
        \/ End("good", TRUE) \/ End("good", FALSE) \/ End("bad", FALSE) \/ End("none", FALSE)
\* The loop ticks, runs end, and a run cannot fail to answer for ever.
Fair == /\ WF_vars(Run) /\ WF_vars(Minute)
        /\ SF_vars(End("good", TRUE) \/ End("good", FALSE) \/ End("bad", FALSE))
Spec == Init /\ [][Next]_vars /\ Fair

TypeOK ==
    /\ {running, forced, asked, owed, caught, start, startNow, replaced, due, refusals, starts, early, onEnding}
         \subseteq BOOLEAN
    /\ answers \in 0 .. MaxAnswers /\ then \in {"none", "go-on", "release", "sign-in"}
\* What is owed an answer is in the book, and the account's sessions wait for it.
OwedIsKept == (refusals => asked \/ owed \/ caught \/ (running /\ forced)) /\ (starts => start)
NeverAskedEarly == ~early
NeverOnAnEndingToken == ~onEnding
EveryRefusalAnswered == refusals ~> ~refusals
EveryStartAnswered == starts ~> ~starts
=============================================================================
