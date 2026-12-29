--------------------------- MODULE AppLimitMoves ---------------------------
(* A request that a usage limit refuses (app/drivers/limit_moves.cpp): it   *)
(* goes on on another of the AI's accounts, or waits first in the queue     *)
(* until something may have changed. Any account may refuse at any time, so *)
(* the server's choice is every choice; which account it prefers and which  *)
(* are known to be out are app_engine_limit_moves_test's. A model's limit   *)
(* is the same machine with one other choice, app_drivers_limit_moves'.     *)
(*                                                                          *)
(*   sent    how many requests there were; each is its number, `peer` those *)
(*           of other AIs                                                   *)
(*   open    the one the open turn works on, 0 for none                     *)
(*   cut     the refused one, first in the queue; 0 for none                *)
(*   q       the others that wait, in order                                 *)
(*   ended   answered, or let go by the person's stop                       *)
(*   waits   "no", "account" (the server is to choose), "left" (it found    *)
(*           nothing)                                                       *)
(*   tried   the accounts that refused this request since it was last let   *)
(*           go on                                                          *)
(*   doomed  the open turn is one the person stopped: it ends as the stop *)
(*           does, whatever it says, also when they have prompted again    *)
(*   held    the account's reset is known, and ahead                        *)
(*   goes    ghost: turns opened for the refused request since then         *)
(*   pinned  the account is one the person named: nexus never leaves it     *)
(*                                                                          *)
(* A step is one commit of the store, so a server that dies between two of  *)
(* them loses nothing but an open turn, whose AI is told to go on (Crash).  *)
(* The turn's end and its request's return to the queue are one step: split *)
(* (Fault "split"), a death between loses it. Other faults: "keep" leaves   *)
(* the request in the queue as its turn opens; "early" opens a turn while   *)
(* the server chooses; "forget" does not remember who refused; "again" lets *)
(* a message that waits already count as new; "stopkeeps" keeps the request *)
(* over a stop; "repin" leaves the server to choose for an account that the *)
(* person has just named.                                                   *)
EXTENDS Naturals, Integers, Sequences, FiniteSets

CONSTANTS Accounts, MaxSent, Fault
VARIABLES acct, sent, peer, open, cut, q, ended, waits, tried, held, stopped, doomed, goes, pinned
vars == <<acct, sent, peer, open, cut, q, ended, waits, tried, held, stopped, doomed, goes, pinned>>

Init == /\ acct \in Accounts /\ sent = 0 /\ peer = {} /\ open = 0 /\ cut = 0 /\ q = <<>> /\ ended = {} /\ waits = "no"
        /\ tried = {} /\ held = FALSE /\ stopped = FALSE /\ doomed = FALSE /\ goes = 0 /\ pinned = FALSE

InQ(s) == {s[k] : k \in 1..Len(s)}

\* The next turn, when nothing holds it: the refused request first. `n`: turns it has had.
Drain(c, s, n, may) ==
    IF ~may \/ (c = 0 /\ s = <<>>) THEN open' = 0 /\ cut' = c /\ q' = s /\ goes' = n
    ELSE IF c # 0 THEN open' = c /\ cut' = (IF Fault = "keep" THEN c ELSE 0) /\ q' = s /\ goes' = n + 1
    ELSE open' = Head(s) /\ cut' = 0 /\ q' = Tail(s) /\ goes' = n

Send(isPeer) ==
    LET id == sent + 1
        lets == waits = "left" /\ (~isPeer \/ ~stopped)
        first == stopped /\ ~isPeer
        s == IF first THEN <<id>> \o q ELSE Append(q, id) IN
    /\ sent < MaxSent /\ (isPeer => ~held)
    /\ sent' = id /\ peer' = (IF isPeer THEN peer \cup {id} ELSE peer)
    /\ stopped' = (stopped /\ isPeer) /\ waits' = (IF lets THEN "no" ELSE waits)
    /\ UNCHANGED <<acct, ended, held, tried, doomed>>
    /\ IF open # 0 THEN q' = s /\ UNCHANGED <<open, cut, goes>>
       ELSE Drain(cut, s, IF lets THEN 0 ELSE goes, ~stopped' /\ (waits' = "no" \/ (Fault = "early" /\ waits' = "account")))

Answer ==
    /\ open # 0 /\ ~doomed /\ ended' = ended \cup {open} /\ tried' = {} /\ held' = FALSE
    /\ Drain(cut, q, 0, TRUE) /\ UNCHANGED <<acct, sent, peer, waits, stopped, doomed>>

\* With a reset said, only where nothing of another AI's waits: what the hold does to those is AppDrivers.tla's.
Refused(reset) ==
    /\ open # 0 /\ ~doomed /\ (reset => (InQ(q) \cup {open}) \cap peer = {})
    /\ open' = 0 /\ waits' = (IF pinned THEN "left" ELSE "account") /\ held' = (held \/ reset)
    /\ cut' = (IF Fault = "split" THEN 0 ELSE open)
    /\ tried' = (IF pinned THEN {} ELSE IF Fault = "forget" THEN {acct} ELSE tried \cup {acct})
    /\ UNCHANGED <<acct, sent, peer, q, ended, stopped, doomed, goes>>

\* The server's choice, and that there is none. The account gone to may itself be known to be out: its book says so.
Move(a) ==
    /\ waits = "account" /\ a # acct /\ a \notin tried /\ acct' = a /\ waits' = "no" /\ held' \in BOOLEAN
    /\ Drain(cut, q, goes, TRUE) /\ UNCHANGED <<sent, peer, ended, tried, stopped, doomed>>
Leave ==
    /\ waits = "account" /\ waits' = "left" /\ tried' = {}
    /\ UNCHANGED <<acct, sent, peer, open, cut, q, ended, held, stopped, doomed, goes>>

\* The person's choice of an account, and the reset.
Choose(a) ==
    /\ open = 0 /\ ~stopped /\ a # acct /\ acct' = a /\ waits' = "no" /\ tried' = {} /\ held' \in BOOLEAN /\ pinned' = TRUE
    /\ Drain(cut, q, 0, TRUE) /\ UNCHANGED <<sent, peer, ended, stopped, doomed>>
\* Naming the account it is on ends a choice of the server's that waits; letting it loose has the server choose for what
\* waits there (/account auto).
Pin ==
    /\ ~pinned /\ pinned' = TRUE
    /\ LET ends == waits = "account" /\ Fault # "repin" IN
       waits' = (IF ends THEN "left" ELSE waits) /\ tried' = (IF ends THEN {} ELSE tried)
    /\ UNCHANGED <<acct, sent, peer, open, cut, q, ended, held, stopped, doomed, goes>>
Unpin ==
    /\ pinned /\ pinned' = FALSE
    /\ IF waits = "left" THEN waits' = "account" /\ tried' = {acct} /\ goes' = 0 ELSE UNCHANGED <<waits, tried, goes>>
    /\ UNCHANGED <<acct, sent, peer, open, cut, q, ended, held, stopped, doomed>>
Reset ==
    /\ held /\ waits = "left" /\ held' = FALSE /\ waits' = "no"
    /\ Drain(cut, q, 0, TRUE) /\ UNCHANGED <<acct, sent, peer, ended, tried, stopped, doomed>>
Again ==
    /\ Fault = "again" /\ waits = "left" /\ ~held /\ InQ(q) \cap peer # {} /\ waits' = "no"
    /\ Drain(cut, q, 0, TRUE) /\ UNCHANGED <<acct, sent, peer, ended, tried, held, stopped, doomed>>

Stop ==
    LET kept == SelectSeq(q, LAMBDA id : id \in peer) IN
    /\ ~stopped /\ stopped' = TRUE /\ doomed' = (open # 0) /\ waits' = "no" /\ tried' = {} /\ goes' = 0 /\ q' = kept
    /\ cut' = (IF Fault = "stopkeeps" THEN cut ELSE 0)
    /\ ended' = ended \cup ((InQ(q) \cup {cut}) \ (InQ(kept) \cup {0}))
    /\ UNCHANGED <<acct, sent, peer, open, held>>
\* It may have answered, which says that the account has credits again.
StopEnds ==
    /\ doomed /\ doomed' = FALSE /\ ended' = ended \cup {open} /\ held' \in {held, FALSE}
    /\ Drain(cut, q, goes, ~stopped) /\ UNCHANGED <<acct, sent, peer, waits, tried, stopped>>

\* The server dies, and the next one opens. The AI of a turn that was open is told to go on with it.
Crash ==
    /\ open' = 0 /\ doomed' = FALSE /\ held' \in {held, FALSE} /\ UNCHANGED <<acct, sent, peer, cut, waits, tried, stopped, goes>>
    /\ q' = (IF open # 0 /\ ~doomed THEN <<open>> \o q ELSE q)
    /\ ended' = (IF doomed THEN ended \cup {open} ELSE ended)
Poll ==
    /\ open = 0 /\ ~stopped /\ waits = "no" /\ (cut # 0 \/ q # <<>>)
    /\ Drain(cut, q, goes, TRUE) /\ UNCHANGED <<acct, sent, peer, ended, waits, tried, held, stopped, doomed>>

Next == \/ /\ \/ Send(TRUE) \/ Send(FALSE) \/ Answer \/ Refused(TRUE) \/ Refused(FALSE) \/ Leave \/ Reset \/ Again
              \/ Stop \/ StopEnds \/ Crash \/ Poll \/ \E a \in Accounts : Move(a)
           /\ UNCHANGED pinned
        \/ Pin \/ Unpin \/ \E a \in Accounts : Choose(a)
Spec == Init /\ [][Next]_vars

TypeOK == /\ acct \in Accounts /\ sent \in 0..MaxSent /\ peer \subseteq 1..sent /\ open \in 0..sent /\ cut \in 0..sent
          /\ InQ(q) \subseteq 1..sent /\ ended \subseteq 1..sent /\ waits \in {"no", "account", "left"} /\ tried \subseteq Accounts
          /\ held \in BOOLEAN /\ pinned \in BOOLEAN /\ stopped \in BOOLEAN /\ doomed \in BOOLEAN /\ (doomed => open # 0) /\ (stopped /\ open # 0 => doomed)
Places(id) == (IF open = id THEN 1 ELSE 0) + (IF cut = id THEN 1 ELSE 0) + Cardinality({k \in 1..Len(q) : q[k] = id})
              + (IF id \in ended THEN 1 ELSE 0)
\* Every request is somewhere: at work, waiting, answered or let go by the person.
NotLost == \A id \in 1..sent : Places(id) >= 1
\* And in one place only: never given twice, never given after its end.
NotDoubled == \A id \in 1..sent : Places(id) <= 1
\* No turn while the server chooses, or once it found nothing.
WaitsIdle == waits # "no" => open = 0
\* Each time it is let go on it goes round the accounts once at most.
NoEndlessLoop == goes <= Cardinality(Accounts)
\* It is let go on once for each thing that may have changed.
OncePerChange == [][waits = "left" /\ waits' = "no" => sent' = sent + 1 \/ acct' # acct \/ (held /\ ~held') \/ stopped' # stopped]_vars
\* An account the person named is never left by nexus: no choice of the server's waits there, and Move is made of one.
PinnedStays == pinned => waits # "account"
\* A stop ends the request, and nothing opens on a stopped AI.
StopEndsIt == stopped => cut = 0
StoppedStays == [][stopped /\ stopped' /\ open = 0 => open' = 0]_vars
=============================================================================
