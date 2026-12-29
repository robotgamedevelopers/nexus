------------------------------- MODULE UsageAsks -------------------------------
\* Who asks what one account has used, when the provider is asked, and who is answered (app/engine/claude_usage.h
\* ClaudeUsageAsks; the engine's usage_waits, begin_claude_usage, usage_after_renewal and answer_usage). v1's rules
\* (models/OutOfCredits.tla Usage, ResultWith): a person asks, never a timer; one lookup at a time, one in five minutes,
\* and one more once the account's reset time has come; a /usage that asks while a lookup is on its way is answered
\* once, when it ends or when it has waited too long, and never from an older reading first (Glenn, 2026-12-28).
\*
\* at: "rest"; "renewing", the lookup waits for the account's renewal, the provider not asked yet; "sent", it is asked.
\* asked: when the provider was last asked: "never", "now" (within five minutes) or "old". reset: the account's reset
\* time: "none", "ahead", or "come", with no lookup sent since. waiting: how many /usage of each conversation wait.
\* Ghosts: early, answers given to a /usage while its lookup was on its way, other than by waiting too long; soon,
\* requests sent within five minutes of the last with no reset time come; unasked, lookups begun by no person.
\*
\* Fault names a reversed witness (models/witnesses/WUsageAsks*.cfg):
\*   old-answer  a /usage answered at once from an older reading while its lookup ran: NeverEarly rejects it
\*   forgets     a lookup's end answers nobody: NobodyForgotten rejects it
\*   often       a lookup whatever the time since the last: OneInFiveMinutes rejects it
\*   timer       a lookup with nobody asking: OnlyWhenAsked rejects it
EXTENDS Naturals

CONSTANTS Conversations, MaxWaiting, Fault

VARIABLES at, asked, reset, waiting, early, soon, unasked
vars == <<at, asked, reset, waiting, early, soon, unasked>>

Nobody == [c \in Conversations |-> 0]
Flying == at # "rest"
\* A lookup may begin: none is on its way, and the last is five minutes old or the reset time came since.
May == ~Flying /\ (asked # "now" \/ reset = "come" \/ Fault = "often")

Init ==
    /\ at = "rest" /\ asked = "never" /\ reset = "none" /\ waiting = Nobody
    /\ early = 0 /\ soon = 0 /\ unasked = 0

Waits(c) ==
    IF Fault = "old-answer"
    THEN /\ early' \in {early, early + 1}
         /\ waiting' = IF early' = early THEN [waiting EXCEPT ![c] = @ + 1] ELSE waiting
    ELSE /\ waiting' = [waiting EXCEPT ![c] = @ + 1] /\ UNCHANGED early

Asks ==
    /\ at' = "sent" /\ asked' = "now" /\ reset' = IF reset = "come" THEN "none" ELSE reset
    /\ soon' = IF asked = "now" /\ reset # "come" THEN soon + 1 ELSE soon

\* /usage in conversation c, a lookup beginning with it: at once, or after the account's renewal. A lookup that cannot
\* begin (signed out, the server closing) is no step: the /usage is answered at once with what is known.
Usage(c) ==
    /\ waiting[c] < MaxWaiting /\ May /\ Waits(c)
    /\ \/ Asks
       \/ at' = "renewing" /\ UNCHANGED <<asked, reset, soon>>
    /\ UNCHANGED unasked
\* /usage while one is on its way: the same one.
UsageToo(c) == waiting[c] < MaxWaiting /\ Flying /\ Waits(c) /\ UNCHANGED <<at, asked, reset, soon, unasked>>
\* The person's switch to the account asks as /usage does, and is answered by nothing.
Switch ==
    /\ May
    /\ \/ Asks
       \/ at' = "renewing" /\ UNCHANGED <<asked, reset, soon>>
    /\ UNCHANGED <<waiting, early, unasked>>

\* The renewal ended with a token to ask with.
Renewed == at = "renewing" /\ Asks /\ UNCHANGED <<waiting, early, unasked>>

\* The lookup ended, or its renewal left no token: everyone who waits is answered. r: the reset time a reading gave
\* ("keep": none was read, the one known stays).
End(r) ==
    /\ Flying /\ (at = "renewing" => r = "keep") /\ at' = "rest"
    /\ waiting' = IF Fault = "forgets" THEN waiting ELSE Nobody
    /\ reset' = IF r = "keep" THEN reset ELSE r
    /\ UNCHANGED <<asked, early, soon, unasked>>

\* A conversation's /usage waited too long: answered with what is known, and the lookup's end answers it no more.
WaitedOut ==
    /\ Flying /\ waiting # Nobody
    /\ waiting' \in {w \in [Conversations -> 0 .. MaxWaiting] : w # waiting /\ \A c \in Conversations : w[c] <= waiting[c]}
    /\ UNCHANGED <<at, asked, reset, early, soon, unasked>>

FiveMinutes == asked = "now" /\ asked' = "old" /\ UNCHANGED <<at, reset, waiting, early, soon, unasked>>
\* Only one after the last request lets one more through.
ResetComes == reset = "ahead" /\ reset' = "come" /\ UNCHANGED <<at, asked, waiting, early, soon, unasked>>

Timer == Fault = "timer" /\ May /\ Asks /\ unasked' = unasked + 1 /\ UNCHANGED <<waiting, early>>

Next ==
    \/ \E c \in Conversations : Usage(c) \/ UsageToo(c)
    \/ Switch \/ Renewed \/ (\E r \in {"keep", "none", "ahead"} : End(r)) \/ WaitedOut \/ FiveMinutes \/ ResetComes
    \/ Timer

Spec == Init /\ [][Next]_vars /\ WF_vars(\E r \in {"keep", "none", "ahead"} : End(r))
Bounded == early <= 1 /\ soon <= 1 /\ unasked <= 1

TypeOK ==
    /\ at \in {"rest", "renewing", "sent"} /\ asked \in {"never", "now", "old"} /\ reset \in {"none", "ahead", "come"}
    /\ waiting \in [Conversations -> 0 .. MaxWaiting] /\ early \in Nat /\ soon \in Nat /\ unasked \in Nat
NeverEarly == early = 0
NobodyForgotten == ~Flying => waiting = Nobody
OneInFiveMinutes == soon = 0
OnlyWhenAsked == unasked = 0
\* Everyone who waits is answered.
Answered == \A c \in Conversations : (waiting[c] > 0) ~> (waiting[c] = 0)
================================================================================
