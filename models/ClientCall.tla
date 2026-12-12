------------------------------ MODULE ClientCall -----------------------------
\* Two windows, three successive requests. A request belongs to the link that
\* issued its turn. Its id is unique over this run. Timeout and disconnect
\* withdraw it but cannot undo an edit which the window already began.
EXTENDS Naturals

Links == {"a", "b"}
Ids == 1..3
VARIABLES last, owner, pending, seen, expired, returned, twice, wrong
vars == <<last, owner, pending, seen, expired, returned, twice, wrong>>

Init == /\ last = 0
        /\ owner = [i \in Ids |-> "none"]
        /\ pending = [l \in Links |-> 0]
        /\ seen = {} /\ expired = {} /\ returned = {}
        /\ twice = FALSE /\ wrong = FALSE

Issue(l, target) ==
    /\ last < 3 /\ pending[target] = 0
    /\ last' = last + 1
    /\ owner' = [owner EXCEPT ![last+1] = l]
    /\ pending' = [pending EXCEPT ![target] = last+1]
    /\ UNCHANGED <<seen, expired, returned, twice, wrong>>

\* The same request can remain in many successive session snapshots.
Start(l, repeat) ==
    LET id == pending[l] IN
    /\ id # 0 /\ (repeat \/ id \notin seen)
    /\ twice' = (twice \/ id \in seen)
    /\ seen' = seen \cup {id}
    /\ UNCHANGED <<last, owner, pending, expired, returned, wrong>>

Withdraw(l) ==
    /\ pending[l] # 0
    /\ expired' = expired \cup {pending[l]}
    /\ pending' = [pending EXCEPT ![l] = 0]
    /\ UNCHANGED <<last, owner, seen, returned, twice, wrong>>

\* A late reply may still arrive from a withdrawn request. An action on
\* another link must not complete the request, even with the right number.
Accept(l, sender, id, ignoreId, ignoreLink) ==
    /\ pending[l] # 0 /\ id \in seen
    /\ (ignoreId \/ id = pending[l]) /\ (ignoreLink \/ l = sender)
    /\ wrong' = (wrong \/ id # pending[l] \/ owner[id] # sender)
    /\ returned' = returned \cup {id}
    /\ pending' = [pending EXCEPT ![l] = 0]
    /\ UNCHANGED <<last, owner, seen, expired, twice>>

Next(fault) ==
    \/ \E l \in Links :
         \/ \E target \in Links : /\ (target = l \/ fault = "route")
                                  /\ Issue(l, target)
         \/ Start(l, fault = "repeat")
         \/ Withdraw(l)
         \/ \E sender \in Links, id \in Ids :
              Accept(l, sender, id, fault = "id", fault = "link")
    \/ last = 3 /\ (\A l \in Links : pending[l] = 0) /\ UNCHANGED vars

\* Give TLC an explicit initial predicate and a nullary next action per case.
NextSpec == Next("none")
NextMisroute == Next("route")
NextRepeatCall == Next("repeat")
NextStaleId == Next("id")
NextOtherLink == Next("link")
OnlyOrigin == \A l \in Links : pending[l] # 0 => owner[pending[l]] = l
Once == ~twice
MatchingReply == ~wrong /\ returned \cap expired = {}
=============================================================================
