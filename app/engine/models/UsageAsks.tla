------------------------------- MODULE UsageAsks -------------------------------
\* Who asks what an account has used, when its provider is asked, and what each card says (app/engine/claude_usage.h
\* ClaudeUsageAsks; the engine's usage_asked, account_chosen, begin_claude_usage, begin_vendor_usage and usage_over).
\* v1's rules for the provider (models/OutOfCredits.tla Usage): a person asks, never a timer; one lookup at a time for an
\* account, one in five minutes, and one more once its reset time has come. Glenn's for the card (2026-12-28: "Make sure
\* usage pops up right away with the current values, and then updates as the result comes back in"): a /usage is answered at
\* once with what is known, and that card is written again when the lookup it started, or found on its way, has read. A card
\* is of the account it was asked on, wherever its conversation is by then. With nothing known there is no card; the
\* lookup's end draws it, unless the conversation has left the account.
\*
\* For each account, at: "rest"; "renewing", the lookup waits for the account's renewal, the provider not asked yet;
\* "sent", it is asked. asked: when the provider was last asked: "never", "now" (within five minutes) or "old". reset:
\* its reset time: "none", "ahead", or "come", with no lookup sent since. known: whether any figure of it is known. on: the
\* account each conversation is on. open: the cards <<conversation, account>> a lookup's end still writes; blank: those of
\* them not drawn yet. drew: the conversations the last step gave a card. wrote: the cards it wrote again.
\* Ghosts: late, a /usage with figures known and no card at once; second, a card more for a /usage that has one; wrong, a
\* card written with another account's figures; lost, a card a reading did not reach; soon, requests sent within five
\* minutes of the last with no reset time come; unasked, lookups begun by no person.
\*
\* Fault names a reversed witness (models/witnesses/WUsageAsks*.cfg):
\*   waits    a /usage waits for its lookup with nothing shown (the engine before): ShownAtOnce rejects it
\*   second   a lookup's end draws a card more: OneCard rejects it
\*   moved    a lookup's end writes the cards of the conversations on its account now: RightCard rejects it
\*   loses    a lookup's end passes over a card whose conversation has moved: NobodyLost rejects it
\*   forgets  a lookup's end writes no card and leaves it open: NobodyForgotten rejects it
\*   often    a lookup whatever the time since the last: OneInFiveMinutes rejects it
\*   timer    a lookup with nobody asking: OnlyWhenAsked rejects it
EXTENDS Naturals

\* Records: whether drew and wrote are kept, for the trace check; the others leave them empty and have fewer states.
CONSTANTS Conversations, Accounts, Fault, Records

VARIABLES at, asked, reset, known, on, open, blank, drew, wrote, late, second, wrong, lost, soon, unasked
ghosts == <<late, second, wrong, lost, soon, unasked>>
vars == <<at, asked, reset, known, on, open, blank, drew, wrote, ghosts>>

Said(cards) == IF Records THEN cards ELSE {}
Flying(a) == at[a] # "rest"
\* A lookup may begin: none is on its way, and the last is five minutes old or the reset time came since.
May(a) == ~Flying(a) /\ (asked[a] # "now" \/ reset[a] = "come" \/ Fault = "often")

Init ==
    /\ at = [a \in Accounts |-> "rest"] /\ asked = [a \in Accounts |-> "never"] /\ reset = [a \in Accounts |-> "none"]
    /\ known \in [Accounts -> BOOLEAN] /\ on \in [Conversations -> Accounts]
    /\ open = {} /\ blank = {} /\ drew = {} /\ wrote = {}
    /\ late = 0 /\ second = 0 /\ wrong = 0 /\ lost = 0 /\ soon = 0 /\ unasked = 0

Sends(a) ==
    /\ at' = [at EXCEPT ![a] = "sent"] /\ asked' = [asked EXCEPT ![a] = "now"]
    /\ reset' = [reset EXCEPT ![a] = IF @ = "come" THEN "none" ELSE @]
    /\ soon' = IF asked[a] = "now" /\ reset[a] # "come" THEN soon + 1 ELSE soon
\* At once, or after the account's renewal.
Begins(a) ==
    /\ May(a)
    /\ Sends(a) \/ (at' = [at EXCEPT ![a] = "renewing"] /\ UNCHANGED <<asked, reset, soon>>)

\* The card of c's /usage, at once when there are figures; `then`: a lookup will write it.
Shows(c, then) ==
    LET a == on[c]  waits == Fault = "waits" /\ then IN
    /\ drew' = Said(IF known[a] /\ ~waits THEN {c} ELSE {})
    /\ late' = IF known[a] /\ waits THEN late + 1 ELSE late
    /\ open' = IF then THEN open \cup {<<c, a>>} ELSE open
    \* One card is owed, however often it asked before there was anything to show.
    /\ blank' = IF known[a] /\ ~waits THEN blank \ {<<c, a>>}
                ELSE IF then /\ <<c, a>> \notin open THEN blank \cup {<<c, a>>} ELSE blank
    /\ wrote' = {} /\ UNCHANGED <<known, on, second, wrong, lost, unasked>>
\* /usage in conversation c: a lookup begins with it, or one is on its way, or none may begin or it could not (signed out,
\* the server closing).
Usage(c) == Begins(on[c]) /\ Shows(c, TRUE)
UsageToo(c) == Flying(on[c]) /\ Shows(c, TRUE) /\ UNCHANGED <<at, asked, reset, soon>>
UsageAlone(c) == ~Flying(on[c]) /\ Shows(c, FALSE) /\ UNCHANGED <<at, asked, reset, soon>>
\* The conversation goes to another account: by its person, who asks as /usage does and is shown nothing, or by the server,
\* which asks nothing.
Moves(c, a) ==
    /\ a # on[c] /\ on' = [on EXCEPT ![c] = a]
    /\ Begins(a) \/ UNCHANGED <<at, asked, reset, soon>>
    /\ drew' = {} /\ wrote' = {} /\ UNCHANGED <<known, open, blank, late, second, wrong, lost, unasked>>

\* The renewal ended with a token to ask with.
Renewed(a) ==
    at[a] = "renewing" /\ Sends(a) /\ drew' = {} /\ wrote' = {}
    /\ UNCHANGED <<known, on, open, blank, late, second, wrong, lost, unasked>>

Of(cards, a) == {p \in cards : p[2] = a}
\* The lookup of a ended, or its renewal left no token. r: the reset time a reading gave; "keep": nothing was read. f:
\* whether the reading had a figure. With none no card changes.
End(a, r, f) ==
    /\ Flying(a) /\ (at[a] = "renewing" => r = "keep") /\ (r = "keep" => ~f) /\ at' = [at EXCEPT ![a] = "rest"]
    /\ LET mine == Of(open, a)  read == f
           due == mine \ blank                                  \* drawn, and to be written again
           owed == {p[1] : p \in {q \in mine \cap blank : on[q[1]] = a}}
           moved == {p \in open \ blank : on[p[1]] = a}
           w == CASE Fault = "moved" -> moved
                  [] Fault = "loses" -> {p \in due : on[p[1]] = a}
                  [] OTHER -> due
           written == IF read /\ Fault # "second" THEN w ELSE {}
       IN IF Fault = "forgets"
          THEN drew' = {} /\ wrote' = {} /\ UNCHANGED <<open, blank, second, wrong, lost>>
          ELSE /\ open' = open \ mine /\ blank' = blank \ mine
               /\ wrote' = Said(written)
               /\ drew' = Said(IF read THEN owed \cup (IF Fault = "second" THEN {p[1] : p \in due} ELSE {}) ELSE {})
               /\ second' = IF read /\ Fault = "second" /\ due # {} THEN second + 1 ELSE second
               /\ wrong' = IF \E p \in written : p[2] # a THEN wrong + 1 ELSE wrong
               /\ lost' = IF read /\ Fault # "second" /\ ~(due \subseteq written) THEN lost + 1 ELSE lost
    /\ known' = [known EXCEPT ![a] = IF r = "keep" THEN @ ELSE f]
    /\ reset' = [reset EXCEPT ![a] = IF r = "keep" THEN @ ELSE r]
    /\ UNCHANGED <<asked, on, late, soon, unasked>>

Still == drew' = {} /\ wrote' = {} /\ UNCHANGED <<at, on, open, blank, late, second, wrong, lost, soon, unasked>>
FiveMinutes(a) == asked[a] = "now" /\ asked' = [asked EXCEPT ![a] = "old"] /\ Still /\ UNCHANGED <<reset, known>>
\* Only one after the last request lets one more through.
ResetComes(a) == reset[a] = "ahead" /\ reset' = [reset EXCEPT ![a] = "come"] /\ Still /\ UNCHANGED <<asked, known>>
\* A turn on the account says a figure.
Learns(a) == ~known[a] /\ known' = [known EXCEPT ![a] = TRUE] /\ Still /\ UNCHANGED <<asked, reset>>

Timer(a) == Fault = "timer" /\ May(a) /\ Sends(a) /\ unasked' = unasked + 1 /\ drew' = {} /\ wrote' = {}
            /\ UNCHANGED <<known, on, open, blank, late, second, wrong, lost>>

Ends(a) == \E r \in {"keep", "none", "ahead"}, f \in BOOLEAN : End(a, r, f)
Next ==
    \/ \E c \in Conversations : Usage(c) \/ UsageToo(c) \/ UsageAlone(c) \/ (\E a \in Accounts : Moves(c, a))
    \/ \E a \in Accounts : Renewed(a) \/ Ends(a) \/ FiveMinutes(a) \/ ResetComes(a) \/ Learns(a) \/ Timer(a)

\* Every lookup ends: the endpoint and the vendor's program have limits, and so has a renewal.
Spec == Init /\ [][Next]_vars /\ \A a \in Accounts : WF_vars(Renewed(a)) /\ WF_vars(Ends(a))
Bounded == \A g \in {late, second, wrong, lost, soon, unasked} : g <= 1

TypeOK ==
    /\ at \in [Accounts -> {"rest", "renewing", "sent"}] /\ asked \in [Accounts -> {"never", "now", "old"}]
    /\ reset \in [Accounts -> {"none", "ahead", "come"}] /\ known \in [Accounts -> BOOLEAN]
    /\ on \in [Conversations -> Accounts] /\ open \subseteq Conversations \X Accounts /\ blank \subseteq open
    /\ drew \subseteq Conversations /\ wrote \subseteq Conversations \X Accounts
ShownAtOnce == late = 0
OneCard == second = 0
RightCard == wrong = 0
NobodyLost == lost = 0
\* A card that is still to be written has its account's lookup on its way.
NobodyForgotten == \A p \in open : Flying(p[2])
OneInFiveMinutes == soon = 0
OnlyWhenAsked == unasked = 0
\* Every card reaches its last figures.
Settled == \A a \in Accounts : (Of(open, a) # {}) ~> (Of(open, a) = {})
================================================================================
