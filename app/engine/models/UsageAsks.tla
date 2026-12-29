------------------------------- MODULE UsageAsks -------------------------------
\* Who asks what an account has used, when its provider is asked, and who is answered (app/engine/claude_usage.h
\* ClaudeUsageAsks; the engine's usage_waits, account_chosen, begin_claude_usage, begin_vendor_usage and answer_usage).
\* v1's rules (models/OutOfCredits.tla Usage, ResultWith): a person asks, never a timer; one lookup at a time for an
\* account, one in five minutes, and one more once its reset time has come; a /usage that asks while a lookup is on its
\* way is answered once, when it ends or when it has waited too long, and never from an older reading first (Glenn,
\* 2026-12-28). A conversation moved to another account while it waits is not answered with that account's older reading
\* either: it waits on for that account's lookup, or, with none on its way, for nothing.
\*
\* For each account, at: "rest"; "renewing", the lookup waits for the account's renewal, the provider not asked yet;
\* "sent", it is asked. asked: when the provider was last asked: "never", "now" (within five minutes) or "old". reset:
\* its reset time: "none", "ahead", or "come", with no lookup sent since. on: the account each conversation is on.
\* waiting: the accounts each conversation's /usage waits for.
\* Ghosts: early, answers drawn from an account while its lookup was on its way, but for one that had waited too long;
\* soon, requests sent within five minutes of the last with no reset time come; unasked, lookups begun by no person.
\*
\* Fault names a reversed witness (models/witnesses/WUsageAsks*.cfg):
\*   old-answer  a /usage answered at once from an older reading while its lookup ran: NeverEarly rejects it
\*   moved       a lookup's end answers a conversation since moved to another account: NeverEarly rejects it
\*   forgets     a lookup's end answers nobody: NobodyForgotten rejects it
\*   often       a lookup whatever the time since the last: OneInFiveMinutes rejects it
\*   timer       a lookup with nobody asking: OnlyWhenAsked rejects it
EXTENDS Naturals

CONSTANTS Conversations, Accounts, Fault

VARIABLES at, asked, reset, on, waiting, early, soon, unasked
vars == <<at, asked, reset, on, waiting, early, soon, unasked>>

Flying(a) == at[a] # "rest"
\* A lookup may begin: none is on its way, and the last is five minutes old or the reset time came since.
May(a) == ~Flying(a) /\ (asked[a] # "now" \/ reset[a] = "come" \/ Fault = "often")

Init ==
    /\ at = [a \in Accounts |-> "rest"] /\ asked = [a \in Accounts |-> "never"] /\ reset = [a \in Accounts |-> "none"]
    /\ on \in [Conversations -> Accounts] /\ waiting = [c \in Conversations |-> {}]
    /\ early = 0 /\ soon = 0 /\ unasked = 0

\* c's /usage waits for a: once, however often it asks.
Waits(c, a) ==
    \/ waiting' = [waiting EXCEPT ![c] = @ \cup {a}] /\ UNCHANGED early
    \/ Fault = "old-answer" /\ early' = early + 1 /\ UNCHANGED waiting

Sends(a) ==
    /\ at' = [at EXCEPT ![a] = "sent"] /\ asked' = [asked EXCEPT ![a] = "now"]
    /\ reset' = [reset EXCEPT ![a] = IF @ = "come" THEN "none" ELSE @]
    /\ soon' = IF asked[a] = "now" /\ reset[a] # "come" THEN soon + 1 ELSE soon
\* At once, or after the account's renewal. A lookup that cannot begin (signed out, the server closing) is no step: the
\* /usage is answered at once with what is known.
Begins(a) ==
    /\ May(a)
    /\ Sends(a) \/ (at' = [at EXCEPT ![a] = "renewing"] /\ UNCHANGED <<asked, reset, soon>>)

\* /usage in conversation c: a lookup begins with it, or one is on its way.
Usage(c) == Begins(on[c]) /\ Waits(c, on[c]) /\ UNCHANGED <<on, unasked>>
UsageToo(c) == Flying(on[c]) /\ Waits(c, on[c]) /\ UNCHANGED <<at, asked, reset, on, soon, unasked>>
\* The conversation goes to another account: by its person, who asks as /usage does and is answered by nothing, or by the
\* server, which asks nothing.
Moves(c, a) ==
    /\ a # on[c] /\ on' = [on EXCEPT ![c] = a]
    /\ Begins(a) \/ UNCHANGED <<at, asked, reset, soon>>
    /\ UNCHANGED <<waiting, early, unasked>>

\* The renewal ended with a token to ask with.
Renewed(a) == at[a] = "renewing" /\ Sends(a) /\ UNCHANGED <<on, waiting, early, unasked>>

\* The lookup ended, or its renewal left no token: everyone who waits for it and is still on the account is answered.
\* r: the reset time a reading gave ("keep": none was read, the one known stays).
End(a, r) ==
    /\ Flying(a) /\ (at[a] = "renewing" => r = "keep") /\ at' = [at EXCEPT ![a] = "rest"]
    /\ LET gone == {c \in Conversations : a \in waiting[c] /\ on[c] # a} IN
       /\ waiting' = IF Fault = "forgets" THEN waiting
                     ELSE [c \in Conversations |-> (waiting[c] \ {a}) \cup
                              IF c \in gone /\ Flying(on[c]) /\ Fault # "moved" THEN {on[c]} ELSE {}]
       /\ early' = IF Fault = "moved" /\ (\E c \in gone : Flying(on[c])) THEN early + 1 ELSE early
    /\ reset' = [reset EXCEPT ![a] = IF r = "keep" THEN @ ELSE r]
    /\ UNCHANGED <<asked, on, soon, unasked>>

\* c's /usage waited too long for a: answered with what is known, and the lookup's end answers it no more.
WaitedOut(c, a) ==
    /\ a \in waiting[c] /\ waiting' = [waiting EXCEPT ![c] = @ \ {a}]
    /\ UNCHANGED <<at, asked, reset, on, early, soon, unasked>>

FiveMinutes(a) ==
    asked[a] = "now" /\ asked' = [asked EXCEPT ![a] = "old"] /\ UNCHANGED <<at, reset, on, waiting, early, soon, unasked>>
\* Only one after the last request lets one more through.
ResetComes(a) ==
    reset[a] = "ahead" /\ reset' = [reset EXCEPT ![a] = "come"] /\ UNCHANGED <<at, asked, on, waiting, early, soon, unasked>>

Timer(a) == Fault = "timer" /\ May(a) /\ Sends(a) /\ unasked' = unasked + 1 /\ UNCHANGED <<on, waiting, early>>

Ends(a) == \E r \in {"keep", "none", "ahead"} : End(a, r)
Next ==
    \/ \E c \in Conversations : Usage(c) \/ UsageToo(c) \/ (\E a \in Accounts : Moves(c, a) \/ WaitedOut(c, a))
    \/ \E a \in Accounts : Renewed(a) \/ Ends(a) \/ FiveMinutes(a) \/ ResetComes(a) \/ Timer(a)

Spec == Init /\ [][Next]_vars /\ \A c \in Conversations, a \in Accounts : WF_vars(WaitedOut(c, a))
Bounded == early <= 1 /\ soon <= 1 /\ unasked <= 1

TypeOK ==
    /\ at \in [Accounts -> {"rest", "renewing", "sent"}] /\ asked \in [Accounts -> {"never", "now", "old"}]
    /\ reset \in [Accounts -> {"none", "ahead", "come"}] /\ on \in [Conversations -> Accounts]
    /\ waiting \in [Conversations -> SUBSET Accounts] /\ early \in Nat /\ soon \in Nat /\ unasked \in Nat
NeverEarly == early = 0
NobodyForgotten == \A c \in Conversations : \A a \in waiting[c] : Flying(a)
OneInFiveMinutes == soon = 0
OnlyWhenAsked == unasked = 0
\* Everyone who waits is answered, or waits no more.
Answered == \A c \in Conversations, a \in Accounts : (a \in waiting[c]) ~> (a \notin waiting[c])
================================================================================
