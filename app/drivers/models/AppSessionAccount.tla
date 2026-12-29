------------------------- MODULE AppSessionAccount -------------------------
(* The person puts a session on another of its AI's accounts
   (app/drivers/session_account.cpp; v1.0.80 Hub::set and Supervisor::retire).
   One session: the account its driver runs on, the one chosen and not taken
   yet, a turn, the child agents, the prompts queued behind it, and the
   account whose limit it says it hit.

   A choice never cuts a turn or a child agent: it waits, stored, and is
   taken in the step that finds neither, or finds the account out, where a
   child agent can do nothing more. The prompts that waited go on it.

   An account whose limit was hit is known to be out until a turn on it
   answers (CreditsBook, the reset time ahead): an idle session put on it
   says so. The person's prompts go there all the same, since that is how it
   is found to be back; nexus's own "go on" waits. The session whose turn hit
   the limit sends nothing until it is on another account.

   The driver that is left is not cut: it is asked to end and has its
   seconds, since it may be storing a login it renewed
   (end_for_account_change). Until it has gone no driver starts on its
   account: what would go there waits in the queue, and goes in the step
   that finds it gone (account_driver_ends, start_after_old_driver). Another
   account's driver waits for nothing. It always goes: it is killed when its
   seconds are over (DriverEnding), which is the fairness of Gone.

   Fault selects a broken variant for the reversed witnesses:
     "cut"    the choice is taken at once, whatever runs
     "relabel" the session's account changes at once, its running driver not
     "forget" a restart of the server loses a choice not taken yet
     "stuck"  a choice not taken at the turn's end is never taken
     "compact" the person's /compact ends an open turn
     "together" a driver starts on an account while the one that left it ends
     "asleep"  what waits for a driver to go is not looked at when it has *)
EXTENDS Naturals

CONSTANTS Accounts, MaxQueue, MaxKids, Fault

VARIABLES
    acct,    \* the account the session's driver runs on (SessionConfig::account)
    next,    \* the one chosen and not taken yet; 0 for none (SessionSnapshot::next_account)
    turn,    \* a turn is open
    kids,    \* child agents at work
    q,       \* prompts queued
    out,     \* the account said to be out of credits; 0 for none
    had,     \* the session has had a turn
    book,    \* the accounts known to be out (CreditsBook)
    down,    \* the session's own turn hit the limit: nothing goes (SessionSnapshot::driver_down)
    own,     \* the oldest queued is nexus's "go on", not the person's
    live,    \* a driver runs, on acct
    left,    \* the accounts whose driver was left, asked to end, and has not gone (ReapingDriver::left_account)
    real,    \* ghost: the account the running driver really bills
    want,    \* ghost: the person's last choice
    asked,   \* ghost: the choice standing when the open turn opened, 0 under a child agent
    hit,     \* ghost: the accounts whose limit was really hit
    cuts     \* ghost: a choice ended a turn or a child agent

vars == <<acct, next, turn, kids, q, out, had, book, down, own, live, left, real, want, asked, hit, cuts>>

Now == [acct |-> acct, next |-> next, turn |-> turn, kids |-> kids, q |-> q, out |-> out, had |-> had, real |-> real,
        asked |-> asked, book |-> book, down |-> down, own |-> own, live |-> live, left |-> left]

Known(x, a) == IF a \in x.book THEN a ELSE 0

\* The chosen account taken (apply_next_account): the limit and its hold were the old account's, and it has its own.
Taken(x) ==
    IF x.next # 0 /\ ((~x.turn /\ (x.kids = 0 \/ x.out # 0) /\ Fault # "stuck") \/ Fault = "cut")
    THEN [x EXCEPT !.acct = x.next, !.next = 0, !.turn = FALSE, !.kids = 0,
                        !.out = Known(x, x.next), !.down = FALSE, !.real = x.next,
                        !.left = IF x.live THEN @ \cup {x.acct} ELSE @, !.live = FALSE]
    ELSE x

Opened(x) == [x EXCEPT !.turn = TRUE, !.had = TRUE, !.live = TRUE,
                       !.asked = IF x.kids # 0 THEN 0 ELSE IF x.next # 0 THEN x.next ELSE x.acct]

\* Whether a limit lets one of those queued go: on an account that is out, one of the person's.
Goes(x) == x.out = 0 \/ (~x.down /\ x.q > (IF x.own THEN 1 ELSE 0))

\* The driver it needs cannot start yet: the one that left this account has not gone.
Waits(x) == ~x.live /\ x.acct \in x.left /\ Fault # "together"

\* With no turn open the choice is taken, then the oldest queued prompt that may go opens its turn.

Settle(x) ==
    LET y == Taken(x) IN
    IF ~y.turn /\ y.q > 0 /\ Goes(y) /\ ~Waits(y)
    THEN Opened([y EXCEPT !.q = @ - 1, !.own = IF y.out = 0 THEN FALSE ELSE @]) ELSE y

Set(x) ==
    /\ acct' = x.acct /\ next' = x.next /\ turn' = x.turn /\ kids' = x.kids /\ q' = x.q
    /\ out' = x.out /\ had' = x.had /\ real' = x.real /\ asked' = x.asked
    /\ book' = x.book /\ down' = x.down /\ own' = x.own /\ live' = x.live /\ left' = x.left

Init ==
    /\ acct = 1 /\ next = 0 /\ turn = FALSE /\ kids = 0 /\ q = 0 /\ out = 0 /\ had = FALSE
    /\ book = {} /\ down = FALSE /\ own = FALSE /\ live = FALSE /\ left = {}
    /\ real = 1 /\ want = 1 /\ asked = 0 /\ hit = {} /\ cuts = FALSE

\* The person's prompt: into the queue behind a turn, else its own turn.
Send ==
    /\ out = 0 /\ q < MaxQueue
    /\ Set(Settle([Now EXCEPT !.q = @ + 1]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The person's choice. An idle AI that has had a turn is told to go on, on the new account; on
\* one known to be out, or one whose last driver has not gone, that waits.
Choose(a) ==
    LET shown == IF next # 0 THEN next ELSE acct
        chosen == [Now EXCEPT !.next = IF a = acct THEN 0 ELSE a]
        y == IF Fault = "relabel" THEN [chosen EXCEPT !.acct = a, !.next = 0] ELSE Settle(chosen)
        go == ~turn /\ q = 0 /\ had /\ y.acct # acct /\ ~y.turn /\ Fault # "relabel"
    IN
    /\ a # shown
    /\ Set(IF ~go THEN y ELSE IF y.out = 0 /\ ~Waits(y) THEN Opened(y) ELSE [y EXCEPT !.q = 1, !.own = TRUE])
    /\ want' = a
    /\ cuts' = (cuts \/ (turn /\ ~y.turn) \/ (y.kids < kids /\ out = 0))
    /\ UNCHANGED hit

\* A turn that answered: its account is not out.
Done ==
    /\ turn
    /\ Set(Settle([Now EXCEPT !.turn = FALSE, !.out = 0, !.book = @ \ {acct}]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The harness reports that its account's limit is reached: the turn fails, its request waits first (limit_moves.cpp), and
\* nothing more is sent on that account.
Limit ==
    /\ turn
    /\ hit' = hit \cup {real}
    /\ Set(Settle([Now EXCEPT !.turn = FALSE, !.out = acct, !.down = TRUE, !.book = @ \cup {acct},
                              !.q = @ + 1, !.own = FALSE]))
    /\ UNCHANGED <<want, cuts>>

\* Work of a child agent in a turn is an answer: its account is not out (mark_turn_answered).
Answered(x) == [x EXCEPT !.out = 0, !.book = @ \ {x.acct}]

AgentStarts ==
    /\ turn /\ kids < MaxKids
    /\ Set(Answered([Now EXCEPT !.kids = @ + 1]))
    /\ UNCHANGED <<want, hit, cuts>>

AgentEnds ==
    /\ kids > 0
    /\ Set(IF turn THEN IF kids > 1 THEN Answered([Now EXCEPT !.kids = @ - 1]) ELSE [Now EXCEPT !.kids = @ - 1] ELSE Settle([Now EXCEPT !.kids = @ - 1]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The server goes and comes back: its driver, the turn and the child agents are gone, what is stored stays. A turn it cut is
\* gone on with, by nexus's own "go on", on the account chosen by then; on one known to be out that waits.
Restart ==
    /\ q = 0 /\ out = 0
    /\ Set(Settle([Now EXCEPT !.turn = FALSE, !.kids = 0, !.real = acct, !.q = IF turn THEN 1 ELSE 0, !.own = turn,
                              !.live = FALSE, !.left = {},
                              !.next = IF Fault = "forget" THEN 0 ELSE @]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The person's /compact (compact_session): with no turn open and nothing queued but what a limit refused
\* (a session down by its own limit has that one first), the driver ends with its child agents, by the person's own word; a choice that waited for them is taken. At work it is refused and changes nothing.
Compact ==
    /\ ~turn \/ Fault = "compact"
    /\ q = 0 \/ (down /\ q = 1)
    /\ Set(Settle([Now EXCEPT !.turn = FALSE, !.kids = 0, !.real = acct, !.live = FALSE]))
    /\ cuts' = (cuts \/ turn)
    /\ UNCHANGED <<want, hit>>

\* The driver that was left on `a` has gone, by itself or killed at the end of its seconds: what waited for it goes.
Gone(a) ==
    /\ a \in left
    /\ LET x == [Now EXCEPT !.left = @ \ {a}] IN Set(IF Fault = "asleep" THEN x ELSE Settle(x))
    /\ UNCHANGED <<want, hit, cuts>>

Next == Send \/ Compact \/ Done \/ Limit \/ AgentStarts \/ AgentEnds \/ Restart
        \/ \E a \in Accounts : Choose(a) \/ Gone(a)

Spec == Init /\ [][Next]_vars
FairSpec == Spec /\ \A a \in Accounts : WF_vars(Gone(a))

TypeOK ==
    /\ acct \in Accounts /\ next \in Accounts \cup {0} /\ next # acct
    /\ turn \in BOOLEAN /\ had \in BOOLEAN /\ cuts \in BOOLEAN
    /\ kids \in 0..MaxKids /\ q \in 0..MaxQueue + 1
    /\ out \in Accounts \cup {0} /\ hit \subseteq Accounts
    /\ book \subseteq Accounts /\ down \in BOOLEAN /\ own \in BOOLEAN /\ (own => q > 0)
    /\ live \in BOOLEAN /\ left \subseteq Accounts /\ (turn \/ kids > 0 => live)

\* Only the person's own stop ends their work: a choice of account never does.
NothingCut == ~cuts

\* What the session shows is the person's last choice, over any restart.
ChoiceKept == want = (IF next # 0 THEN next ELSE acct)

\* A turn that opens with no child agent at work opens on the account chosen by then.
NextTurnOnChoice == turn /\ asked # 0 => real = asked

\* An account is said to be out only when its own limit was hit.
LimitIsItsAccounts == (out # 0 => out \in hit) /\ book \subseteq hit

\* On an account known to be out the session says so, whichever way it came there.
SaysItIsOut == acct \in book => out = acct

\* The session's account is the one its driver bills.
BillsWhatItSays == real = acct

\* With nothing running that could go on, the choice has been taken.
TakenWhenIdle == ~turn /\ (kids = 0 \/ out # 0) => next = 0

\* No driver runs on an account while the one that left it still ends: it may be storing the login the next would use.
NeverTwoOnOneLogin == live => acct \notin left

\* What may go is held by nothing but such a driver.
Held == ~turn /\ q > 0 /\ Goes(Now)
HeldByTheOldDriverOnly == Held => acct \in left

\* And not for ever: it goes, unless the person puts the session on an account whose limit holds it.
NeverWaitsForEver == Held ~> (turn \/ ~Goes(Now))
=============================================================================
