------------------------------- MODULE UsageAsks -------------------------------
\* Who asks what an account has used, when its provider is asked, and who is answered (app/engine/claude_usage.h
\* ClaudeUsageAsks; the engine's usage_waits, account_chosen, begin_claude_usage, begin_vendor_usage and answer_usage).
\* v1's rules (models/OutOfCredits.tla Usage, ResultWith): a person asks, never a timer; one lookup at a time for an
\* account, one in five minutes, and one more once its reset time has come; a /usage that asks while a lookup is on its
\* way is answered once, when it ends or when it has waited too long, and never from an older reading first (Glenn,
\* 2026-12-28). A conversation may be moved to another account while it waits. It gets one card all the same, of the
\* account it is on when a lookup ends, any lookup: that account's own is not on its way, and it is the one that ended or
\* was asked within five minutes. While it is on its way the conversation waits on. An account nobody asked about gives no
\* card: what is known of it may be days old.
\*
\* For each account, at: "rest"; "renewing", the lookup waits for the account's renewal, the provider not asked yet;
\* "sent", it is asked. asked: when the provider was last asked: "never", "now" (within five minutes) or "old". reset:
\* its reset time: "none", "ahead", or "come", with no lookup sent since. on: the account each conversation is on.
\* waiting: the conversations whose /usage waits. answered: those the last step gave their card.
\* Ghosts: early, answers drawn from an account while its lookup was on its way, but for one that had waited too long;
\* lost, conversations sent away with nothing though their account was asked;
\* soon, requests sent within five minutes of the last with no reset time come; unasked, lookups begun by no person.
\*
\* Fault names a reversed witness (models/witnesses/WUsageAsks*.cfg):
\*   old-answer  a /usage answered at once from an older reading while its lookup ran: NeverEarly rejects it
\*   moved       a lookup's end answers a conversation since moved to another account: NeverEarly rejects it
\*   twice       a /usage answered at once leaves an earlier one of its conversation waiting: OneCard rejects it
\*   loses       a conversation since moved is sent away with nothing, its new account asked or not: NobodyLost rejects it
\*   forgets     a lookup's end answers nobody: NobodyForgotten rejects it
\*   often       a lookup whatever the time since the last: OneInFiveMinutes rejects it
\*   timer       a lookup with nobody asking: OnlyWhenAsked rejects it
EXTENDS Naturals

CONSTANTS Conversations, Accounts, Fault

VARIABLES at, asked, reset, on, waiting, answered, early, lost, soon, unasked
vars == <<at, asked, reset, on, waiting, answered, early, lost, soon, unasked>>

Flying(a) == at[a] # "rest"
\* A lookup may begin: none is on its way, and the last is five minutes old or the reset time came since.
May(a) == ~Flying(a) /\ (asked[a] # "now" \/ reset[a] = "come" \/ Fault = "often")

Init ==
    /\ at = [a \in Accounts |-> "rest"] /\ asked = [a \in Accounts |-> "never"] /\ reset = [a \in Accounts |-> "none"]
    /\ on \in [Conversations -> Accounts] /\ waiting = {} /\ answered = {}
    /\ early = 0 /\ lost = 0 /\ soon = 0 /\ unasked = 0

\* c's /usage waits: once, however often it asks. The last one's time counts (time is WaitedOut's, which may come always).
Waits(c) ==
    /\ answered' = {} /\ UNCHANGED lost
    /\ \/ waiting' = waiting \cup {c} /\ UNCHANGED early
       \/ Fault = "old-answer" /\ early' = early + 1 /\ UNCHANGED waiting

Sends(a) ==
    /\ at' = [at EXCEPT ![a] = "sent"] /\ asked' = [asked EXCEPT ![a] = "now"]
    /\ reset' = [reset EXCEPT ![a] = IF @ = "come" THEN "none" ELSE @]
    /\ soon' = IF asked[a] = "now" /\ reset[a] # "come" THEN soon + 1 ELSE soon
\* At once, or after the account's renewal. A lookup that cannot begin (signed out, the server closing) is no
\* step: the /usage is answered at once.
Begins(a) ==
    /\ May(a)
    /\ Sends(a) \/ (at' = [at EXCEPT ![a] = "renewing"] /\ UNCHANGED <<asked, reset, soon>>)

\* /usage in conversation c: a lookup begins with it, or one is on its way.
Usage(c) == Begins(on[c]) /\ Waits(c) /\ UNCHANGED <<on, unasked>>
UsageToo(c) == Flying(on[c]) /\ Waits(c) /\ UNCHANGED <<at, asked, reset, on, soon, unasked>>
\* None is on its way and none may begin, or it could not: the /usage is answered at once, with what is known. An earlier
\* one of the same conversation, asked on another account, waits no more: this is its card.
AtOnce(c) ==
    /\ ~Flying(on[c]) /\ answered' = {c} /\ waiting' = IF Fault = "twice" THEN waiting ELSE waiting \ {c}
    /\ UNCHANGED <<at, asked, reset, on, early, lost, soon, unasked>>
\* The conversation goes to another account: by its person, who asks as /usage does and is answered by nothing, or by the
\* server, which asks nothing.
Moves(c, a) ==
    /\ a # on[c] /\ on' = [on EXCEPT ![c] = a]
    /\ Begins(a) \/ UNCHANGED <<at, asked, reset, soon>>
    /\ answered' = {} /\ UNCHANGED <<waiting, early, lost, unasked>>

\* The renewal ended with a token to ask with.
Renewed(a) == at[a] = "renewing" /\ Sends(a) /\ answered' = {} /\ UNCHANGED <<on, waiting, early, lost, unasked>>

\* What is known of account b may be shown for a card: its lookup is the one that ended (a), or it was asked lately.
Known(b, a) == b = a \/ asked[b] = "now"

\* The lookup of a ended, or its renewal left no token. Everyone who waits is looked at. r: the reset time a reading gave
\* ("keep": none was read, the one known stays).
End(a, r) ==
    /\ Flying(a) /\ (at[a] = "renewing" => r = "keep") /\ at' = [at EXCEPT ![a] = "rest"]
    /\ LET held == {c \in waiting : on[c] # a /\ Flying(on[c])}
           gone == IF Fault = "loses" THEN {c \in waiting \ held : on[c] # a} ELSE {c \in waiting \ held : ~Known(on[c], a)}
       IN CASE Fault = "forgets" -> waiting' = waiting /\ answered' = {} /\ UNCHANGED <<early, lost>>
            [] Fault = "moved"   -> waiting' = {} /\ answered' = waiting /\ UNCHANGED lost
                                    /\ early' = IF held # {} THEN early + 1 ELSE early
            [] OTHER             -> waiting' = held /\ answered' = (waiting \ held) \ gone /\ UNCHANGED early
                                    /\ lost' = IF \E c \in gone : Known(on[c], a) THEN lost + 1 ELSE lost
    /\ reset' = [reset EXCEPT ![a] = IF r = "keep" THEN @ ELSE r]
    /\ UNCHANGED <<asked, on, soon, unasked>>

\* The /usage of the conversations S waited too long: each is answered with what is known, its account's lookup on its way
\* or not, unless nobody asked about the account. No lookup's end answers it any more.
WaitedOut(S) ==
    /\ S # {} /\ S \subseteq waiting /\ waiting' = waiting \ S
    /\ answered' = {c \in S : Flying(on[c]) \/ asked[on[c]] = "now"}
    /\ UNCHANGED <<at, asked, reset, on, early, lost, soon, unasked>>

FiveMinutes(a) ==
    asked[a] = "now" /\ asked' = [asked EXCEPT ![a] = "old"] /\ answered' = {}
    /\ UNCHANGED <<at, reset, on, waiting, early, lost, soon, unasked>>
\* Only one after the last request lets one more through.
ResetComes(a) ==
    reset[a] = "ahead" /\ reset' = [reset EXCEPT ![a] = "come"] /\ answered' = {}
    /\ UNCHANGED <<at, asked, on, waiting, early, lost, soon, unasked>>

Timer(a) == Fault = "timer" /\ May(a) /\ Sends(a) /\ unasked' = unasked + 1 /\ answered' = {}
            /\ UNCHANGED <<on, waiting, early, lost>>

Ends(a) == \E r \in {"keep", "none", "ahead"} : End(a, r)
Next ==
    \/ \E c \in Conversations : Usage(c) \/ UsageToo(c) \/ AtOnce(c) \/ WaitedOut({c}) \/ (\E a \in Accounts : Moves(c, a))
    \/ \E a \in Accounts : Renewed(a) \/ Ends(a) \/ FiveMinutes(a) \/ ResetComes(a) \/ Timer(a)

Spec == Init /\ [][Next]_vars /\ \A c \in Conversations : WF_vars(WaitedOut({c}))
Bounded == early <= 1 /\ lost <= 1 /\ soon <= 1 /\ unasked <= 1

TypeOK ==
    /\ at \in [Accounts -> {"rest", "renewing", "sent"}] /\ asked \in [Accounts -> {"never", "now", "old"}]
    /\ reset \in [Accounts -> {"none", "ahead", "come"}] /\ on \in [Conversations -> Accounts]
    /\ waiting \subseteq Conversations /\ answered \subseteq Conversations /\ early \in Nat /\ lost \in Nat /\ soon \in Nat /\ unasked \in Nat
NeverEarly == early = 0
NobodyLost == lost = 0
\* Who was just given a card waits for no other.
OneCard == answered \cap waiting = {}
\* While anyone waits a lookup is on its way, whose end looks at everyone again.
NobodyForgotten == waiting # {} => \E a \in Accounts : Flying(a)
OneInFiveMinutes == soon = 0
OnlyWhenAsked == unasked = 0
\* Everyone who waits is answered, or waits no more.
Answered == \A c \in Conversations : (c \in waiting) ~> (c \notin waiting)
================================================================================
