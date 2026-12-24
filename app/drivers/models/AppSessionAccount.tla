------------------------- MODULE AppSessionAccount -------------------------
(* The person puts a session on another of its AI's accounts
   (app/drivers/session_account.cpp; v1.0.80 Hub::set and Supervisor::retire).
   One session: the account its driver runs on, the one chosen and not taken
   yet, a turn, the child agents, the prompts queued behind it, and the
   account whose limit it says it hit.

   A choice never cuts a turn or a child agent: it waits, stored, and is
   taken in the step that finds neither, or finds the account out, where a
   child agent can do nothing more. The prompts that waited go on it.

   Fault selects a broken variant for the reversed witnesses:
     "cut"    the choice is taken at once, whatever runs
     "relabel" the session's account changes at once, its running driver not
     "forget" a restart of the server loses a choice not taken yet
     "stuck"  a choice not taken at the turn's end is never taken
     "compact" the person's /compact ends an open turn *)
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
    real,    \* ghost: the account the running driver really bills
    want,    \* ghost: the person's last choice
    asked,   \* ghost: the choice standing when the open turn opened, 0 under a child agent
    hit,     \* ghost: the accounts whose limit was really hit
    cuts     \* ghost: a choice ended a turn or a child agent

vars == <<acct, next, turn, kids, q, out, had, real, want, asked, hit, cuts>>

State(a, n, t, k, w, o, h, r, sk) ==
    [acct |-> a, next |-> n, turn |-> t, kids |-> k, q |-> w, out |-> o, had |-> h, real |-> r, asked |-> sk]

\* The chosen account taken (apply_next_account): the limit and its hold were the old account's.
Taken(x) ==
    IF x.next # 0 /\ ((~x.turn /\ (x.kids = 0 \/ x.out # 0) /\ Fault # "stuck") \/ Fault = "cut")
    THEN [x EXCEPT !.acct = x.next, !.next = 0, !.turn = FALSE, !.kids = 0, !.out = 0, !.real = x.next]
    ELSE x

Opened(x) == [x EXCEPT !.turn = TRUE, !.had = TRUE,
                       !.asked = IF x.kids # 0 THEN 0 ELSE IF x.next # 0 THEN x.next ELSE x.acct]

\* With no turn open the choice is taken, then the oldest queued prompt opens its turn; a limit holds them.
Settle(x) ==
    LET y == Taken(x) IN
    IF ~y.turn /\ y.q > 0 /\ y.out = 0 THEN Opened([y EXCEPT !.q = @ - 1]) ELSE y

Now == State(acct, next, turn, kids, q, out, had, real, asked)

Set(x) ==
    /\ acct' = x.acct /\ next' = x.next /\ turn' = x.turn /\ kids' = x.kids /\ q' = x.q
    /\ out' = x.out /\ had' = x.had /\ real' = x.real /\ asked' = x.asked

Init ==
    /\ acct = 1 /\ next = 0 /\ turn = FALSE /\ kids = 0 /\ q = 0 /\ out = 0 /\ had = FALSE
    /\ real = 1 /\ want = 1 /\ asked = 0 /\ hit = {} /\ cuts = FALSE

\* The person's prompt: into the queue behind a turn, else its own turn.
Send ==
    /\ out = 0 /\ q < MaxQueue
    /\ Set(Settle([Now EXCEPT !.q = @ + 1]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The person's choice. An idle AI that has had a turn is told to go on, on the new account.
Choose(a) ==
    LET shown == IF next # 0 THEN next ELSE acct
        chosen == [Now EXCEPT !.next = IF a = acct THEN 0 ELSE a]
        y == IF Fault = "relabel" THEN [chosen EXCEPT !.acct = a, !.next = 0] ELSE Settle(chosen)
        go == ~turn /\ q = 0 /\ had /\ y.acct # acct /\ ~y.turn /\ Fault # "relabel"
    IN
    /\ a # shown
    /\ Set(IF go THEN Opened(y) ELSE y)
    /\ want' = a
    /\ cuts' = (cuts \/ (turn /\ ~y.turn) \/ (y.kids < kids /\ out = 0))
    /\ UNCHANGED hit

Done ==
    /\ turn
    /\ Set(Settle([Now EXCEPT !.turn = FALSE]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The harness reports that its account's limit is reached: the turn fails and nothing more is sent on that account.
Limit ==
    /\ turn
    /\ hit' = hit \cup {real}
    /\ Set(Settle([Now EXCEPT !.turn = FALSE, !.out = acct]))
    /\ UNCHANGED <<want, cuts>>

AgentStarts ==
    /\ turn /\ kids < MaxKids
    /\ Set([Now EXCEPT !.kids = @ + 1])
    /\ UNCHANGED <<want, hit, cuts>>

AgentEnds ==
    /\ kids > 0
    /\ Set(IF turn THEN [Now EXCEPT !.kids = @ - 1] ELSE Settle([Now EXCEPT !.kids = @ - 1]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The server goes and comes back: its driver, the turn and the child agents are gone, what is stored stays.
Restart ==
    /\ q = 0 /\ out = 0
    /\ Set(Settle([Now EXCEPT !.turn = FALSE, !.kids = 0, !.real = acct,
                              !.next = IF Fault = "forget" THEN 0 ELSE @]))
    /\ UNCHANGED <<want, hit, cuts>>

\* The person's /compact (compact_session): with no turn open and nothing queued, the driver ends with its child agents,
\* by the person's own word; a choice that waited for them is taken. At work it is refused and changes nothing.
Compact ==
    /\ ~turn \/ Fault = "compact"
    /\ q = 0
    /\ Set(Settle([Now EXCEPT !.turn = FALSE, !.kids = 0, !.real = acct]))
    /\ cuts' = (cuts \/ turn)
    /\ UNCHANGED <<want, hit>>

Next == Send \/ Compact \/ Done \/ Limit \/ AgentStarts \/ AgentEnds \/ Restart \/ \E a \in Accounts : Choose(a)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ acct \in Accounts /\ next \in Accounts \cup {0} /\ next # acct
    /\ turn \in BOOLEAN /\ had \in BOOLEAN /\ cuts \in BOOLEAN
    /\ kids \in 0..MaxKids /\ q \in 0..MaxQueue
    /\ out \in Accounts \cup {0} /\ hit \subseteq Accounts

\* Only the person's own stop ends their work: a choice of account never does.
NothingCut == ~cuts

\* What the session shows is the person's last choice, over any restart.
ChoiceKept == want = (IF next # 0 THEN next ELSE acct)

\* A turn that opens with no child agent at work opens on the account chosen by then.
NextTurnOnChoice == turn /\ asked # 0 => real = asked

\* An account is said to be out only when its own limit was hit.
LimitIsItsAccounts == out # 0 => out \in hit

\* The session's account is the one its driver bills.
BillsWhatItSays == real = acct

\* With nothing running that could go on, the choice has been taken.
TakenWhenIdle == ~turn /\ (kids = 0 \/ out # 0) => next = 0
=============================================================================
