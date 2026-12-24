---------------------------- MODULE SecretsEnded ----------------------------
(***************************************************************************)
(* The layout under Secrets.tla's late answer: the ended requests the      *)
(* server remembers (SecretDesk::ended_ and remember(), app/signin/          *)
(* secrets.cpp), a map by id with room for Kept, past which the oldest is  *)
(* forgotten. Secrets.tla takes an answer for an expired request while no  *)
(* later request of its account was open, held, stored or expired          *)
(* (Latest); the code can decide that only from what it remembers          *)
(* (CodeTakes). Forgetting the oldest regardless would forget an expired   *)
(* request that is still the newest of its account, and drop the person's  *)
(* late paste (WSecEndedOldest); keeping every expired one would forget a  *)
(* later stored one first, and store a stale paste over it                 *)
(* (WSecEndedKeepExpired). The rule: forget the oldest that is not an      *)
(* expired request still the newest of its account among those            *)
(* remembered (Pinned), at most one per account. KeptAgrees: the code      *)
(* takes a late answer exactly when Secrets.tla does.                      *)
(*                                                                         *)
(* Writes, held values, windows and restarts are Secrets.tla's: here an    *)
(* answer is stored at once. app/signin/tests/secrets_ended_walk.cpp binds the   *)
(* code (a SecretDesk with room for Kept) to this module                   *)
(* (SecretsEndedTrace.tla).                                                *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Accounts, MaxRequests, Kept

ASSUME MaxRequests >= 1 /\ Kept >= 1

VARIABLES
    next,   \* the next request id
    st,     \* each id's state: unused, open, refused, expired, stored (ghost: what Secrets.tla's req holds)
    acct,   \* each id's account
    kept,   \* the ended requests remembered (SecretDesk::ended_)
    file    \* the request whose value each account's file holds, 0 for none

vars == <<next, st, acct, kept, file>>

Ids == 1 .. MaxRequests
NoAcct == "none"
Min(S) == CHOOSE x \in S : \A y \in S : x <= y

Busy(a) == \E q \in Ids : st[q] = "open" /\ acct[q] = a

\* Secrets.tla Latest: no later request of r's account was open, held, stored or expired.
Latest(r) == \A q \in Ids : q > r /\ acct[q] = acct[r] => st[q] \in {"unused", "refused"}

\* SecretDesk::newestEnded: among the remembered, no later one of x's account ended other than refused.
NewestIn(x, S, s) == \A q \in S : q > x /\ acct[q] = acct[x] => s[q] = "refused"
Pinned(x, S, s) == s[x] = "expired" /\ NewestIn(x, S, s)

\* SecretDesk::remember: past Kept, from the oldest, each one not pinned is forgotten.
RECURSIVE Trim(_, _, _)
Trim(S, from, s) ==
    LET later == {x \in S : x >= from}
    IN IF Cardinality(S) <= Kept \/ later = {} THEN S
       ELSE LET x == Min(later)
            IN IF Pinned(x, S, s) THEN Trim(S, x + 1, s) ELSE Trim(S \ {x}, x + 1, s)

Remembered(S, s) == Trim(S, 1, s)

\* SecretDesk::answer for a request no longer open: taken while it is remembered, expired, and the newest of its account
\* (nothing open for it, nothing later remembered but refusals).
CodeTakes(r) == r \in kept /\ st[r] = "expired" /\ ~Busy(acct[r]) /\ NewestIn(r, kept, st)

Init ==
    /\ next = 1
    /\ st = [r \in Ids |-> "unused"]
    /\ acct = [r \in Ids |-> NoAcct]
    /\ kept = {}
    /\ file = [a \in Accounts |-> 0]

\* Request r ends in state s and is remembered; R is the rule that trims what is remembered.
EndWith(R(_, _), r, s) ==
    /\ st' = [st EXCEPT ![r] = s]
    /\ kept' = R(kept \cup {r}, st')

\* An ask: refused at once (and remembered) when one is open for its account, else open.
AskWith(R(_, _), a) ==
    /\ next <= MaxRequests
    /\ next' = next + 1
    /\ acct' = [acct EXCEPT ![next] = a]
    /\ IF Busy(a) THEN EndWith(R, next, "refused") ELSE st' = [st EXCEPT ![next] = "open"] /\ UNCHANGED kept
    /\ UNCHANGED file

CancelWith(R(_, _), r) ==
    /\ st[r] = "open"
    /\ EndWith(R, r, "refused")
    /\ UNCHANGED <<next, acct, file>>

ExpireWith(R(_, _), r) ==
    /\ st[r] = "open"
    /\ EndWith(R, r, "expired")
    /\ UNCHANGED <<next, acct, file>>

\* An answer for an open request, or a late one the code takes, is stored; any other is late: nothing changes.
AnswerWith(R(_, _), r) ==
    /\ st[r] \in {"open", "expired"}
    /\ IF st[r] = "open" \/ CodeTakes(r)
       THEN /\ EndWith(R, r, "stored")
            /\ file' = [file EXCEPT ![acct[r]] = r]
       ELSE UNCHANGED <<st, kept, file>>
    /\ UNCHANGED <<next, acct>>

\* Every id asked and none open or expired: the behaviour has run its course.
Done == next > MaxRequests /\ \A r \in Ids : st[r] \notin {"open", "expired"} /\ UNCHANGED vars

NextWith(R(_, _)) ==
    \/ \E a \in Accounts : AskWith(R, a)
    \/ \E r \in Ids : CancelWith(R, r) \/ ExpireWith(R, r) \/ AnswerWith(R, r)
    \/ Done

Ask(a) == AskWith(Remembered, a)
Cancel(r) == CancelWith(Remembered, r)
Expire(r) == ExpireWith(Remembered, r)
Answer(r) == AnswerWith(Remembered, r)
Next == NextWith(Remembered)

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------

TypeOK ==
    /\ next \in 1 .. MaxRequests + 1
    /\ st \in [Ids -> {"unused", "open", "refused", "expired", "stored"}]
    /\ kept \subseteq {r \in Ids : st[r] \in {"refused", "expired", "stored"}}
    /\ file \in [Accounts -> 0 .. MaxRequests]

\* The code takes a late answer exactly when Secrets.tla does.
KeptAgrees == \A r \in Ids : st[r] = "expired" => (CodeTakes(r) <=> Latest(r))
\* What is remembered stays bounded: Kept, and at most one pinned per account beyond it.
KeptBounded == Cardinality(kept) <= Kept + Cardinality(Accounts)
=============================================================================
