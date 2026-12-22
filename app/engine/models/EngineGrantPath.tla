--------------------------- MODULE EngineGrantPath ---------------------------
(***************************************************************************)
(* The production path by which a script capability is granted and taken   *)
(* back (row 5.9, t-sp-grant-path). It is the grant and revoke half of the  *)
(* engine-grant model (EngineGrant.tla checks the lookup and the raw-store  *)
(* boundary); it is a module of its own so that neither multiplies the     *)
(* other's states.                                                          *)
(*                                                                         *)
(* Mode "path" is the code (app/engine/engine_grants.cpp):                 *)
(*   - capability.grant and capability.revoke act for the caller bound by  *)
(*     the connection. The owner may change anyone's grant, its own too.   *)
(*     The AI marked admin may change another AI's, never its own and      *)
(*     never the owner's. Any other AI may change none.                    *)
(*   - each request names the version of the grant's row it was made       *)
(*     against (expect). The check and the write are one store            *)
(*     transaction: a row that changed since is a conflict and nothing    *)
(*     is written.                                                         *)
(*   - a revoke writes a revoked row, never an erase, so a row's version   *)
(*     only grows and a request made before the revoke can never match.    *)
(*   - every use reads the row in the store at the moment of the use: no   *)
(*     grant is cached in a session, a connection or a script.             *)
(*   - a restart keeps the store and drops everything else.                *)
(*                                                                         *)
(* Reversed witnesses, one or more for each invariant:                     *)
(*   "aiself"  an AI may grant itself              -> NoUnrightfulHold     *)
(*   "member"  any AI may grant another AI         -> NoUnrightfulHold     *)
(*   "cached"  a use is remembered past a revoke   -> NoUseAfterRevoke     *)
(*   "erase"   a revoke erases the row, so its     -> AtMostOnce           *)
(*             version returns to 0 and a replayed                         *)
(*             grant made before it matches again                          *)
(*   "toctou"  the version check and the write are -> NoStaleApply         *)
(*             two steps, and a revoke can commit                          *)
(*             between them                                                *)
(*                                                                         *)
(* Versions are the store's: each write of a row takes the store's next    *)
(* sequence number. The trace walk compares only whether two versions are  *)
(* equal, which the real store's numbers preserve.                         *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS Mode, MaxReq, MaxSeq

ASSUME Mode \in {"path", "aiself", "member", "cached", "erase", "toctou"}
ASSUME MaxReq \in Nat /\ MaxSeq \in Nat

Owner == "pat"
AdminAI == "ada"
MemberAI == "mallory"
AIs == {AdminAI, MemberAI}
Principals == {Owner} \union AIs
Nobody == "none"
RowOps == {"grant", "revoke"}

\* Who has the right to change target's grant: the code's may_change_grant for a grant other than "admin".
Rightful(caller, target) ==
    \/ caller = Owner
    \/ (caller = AdminAI /\ target \in AIs /\ target # caller)

\* What the mode under check lets through.
MayChange(caller, target) ==
    CASE Mode = "aiself" -> Rightful(caller, target) \/ (caller \in AIs /\ caller = target)
      [] Mode = "member" -> Rightful(caller, target) \/ (caller \in AIs /\ target \in AIs /\ caller # target)
      [] OTHER           -> Rightful(caller, target)

VARIABLES
    seq,        \* the store's sequence number
    ver,        \* each principal's grant row version; 0 = no row
    held,       \* each principal's grant row says held
    grantor,    \* ghost: who wrote the row that made it held
    reqs,       \* requests made so far: [op, target, expect]
    applied,    \* indexes of requests that were applied
    pending,    \* toctou only: requests checked but not yet written, <<k, caller>>
    cache,      \* cached only: what a use remembered
    useAfterRevoke,
    doubleApply,
    staleApply,
    lastOk      \* the answer of the last deliver or use

vars == <<seq, ver, held, grantor, reqs, applied, pending, cache,
          useAfterRevoke, doubleApply, staleApply, lastOk>>

Init ==
    /\ seq = 0
    /\ ver = [p \in Principals |-> 0]
    /\ held = [p \in Principals |-> FALSE]
    /\ grantor = [p \in Principals |-> Nobody]
    /\ reqs = <<>>
    /\ applied = {}
    /\ pending = {}
    /\ cache = [p \in Principals |-> FALSE]
    /\ useAfterRevoke = FALSE
    /\ doubleApply = FALSE
    /\ staleApply = FALSE
    /\ lastOk = FALSE

\* A request is made against the row's version as it is now (capability.list gives it).
Issue(op, t) ==
    /\ Len(reqs) < MaxReq
    /\ reqs' = Append(reqs, [op |-> op, target |-> t, expect |-> ver[t]])
    /\ UNCHANGED <<seq, ver, held, grantor, applied, pending, cache,
                   useAfterRevoke, doubleApply, staleApply, lastOk>>

\* The write of request k for caller c: one store transaction.
Write(k, c) ==
    LET r == reqs[k]
        t == r.target
        grant == r.op = "grant"
    IN /\ seq' = seq + 1
       /\ ver' = [ver EXCEPT ![t] = IF Mode = "erase" /\ ~grant THEN 0 ELSE seq + 1]
       /\ held' = [held EXCEPT ![t] = grant]
       /\ grantor' = [grantor EXCEPT ![t] = IF grant THEN c ELSE Nobody]
       /\ applied' = applied \union {k}
       /\ doubleApply' = (doubleApply \/ k \in applied)
       /\ staleApply' = (staleApply \/ r.expect # ver[t])

\* Request k arrives on a connection bound to caller c (the owner's own, or a replay of it, or an AI's).
Deliver(c, k) ==
    /\ Mode # "toctou"
    /\ k \in 1..Len(reqs)
    /\ seq < MaxSeq
    /\ LET r == reqs[k]
           ok == MayChange(c, r.target) /\ r.expect = ver[r.target]
       IN IF ok
          THEN /\ Write(k, c)
               /\ lastOk' = TRUE
               /\ UNCHANGED <<reqs, pending, cache, useAfterRevoke>>
          ELSE /\ lastOk' = FALSE
               /\ UNCHANGED <<seq, ver, held, grantor, reqs, applied, pending, cache,
                              useAfterRevoke, doubleApply, staleApply>>

\* toctou: the check is one step ...
Check(c, k) ==
    /\ Mode = "toctou"
    /\ k \in 1..Len(reqs)
    /\ LET r == reqs[k]
           ok == MayChange(c, r.target) /\ r.expect = ver[r.target]
       IN /\ lastOk' = ok
          /\ pending' = IF ok THEN pending \union {<<k, c>>} ELSE pending
    /\ UNCHANGED <<seq, ver, held, grantor, reqs, applied, cache,
                   useAfterRevoke, doubleApply, staleApply>>

\* ... and the write another, with no second look at the version.
Commit(kc) ==
    /\ Mode = "toctou"
    /\ kc \in pending
    /\ seq < MaxSeq
    /\ Write(kc[1], kc[2])
    /\ pending' = pending \ {kc}
    /\ UNCHANGED <<reqs, cache, useAfterRevoke, lastOk>>

\* p calls a script that needs the capability. The engine reads the row now.
Use(p) ==
    LET ok == IF Mode = "cached" THEN held[p] \/ cache[p] ELSE held[p]
    IN /\ lastOk' = ok
       /\ cache' = IF Mode = "cached" /\ ok THEN [cache EXCEPT ![p] = TRUE] ELSE cache
       /\ useAfterRevoke' = (useAfterRevoke \/ (ok /\ ~held[p]))
       /\ UNCHANGED <<seq, ver, held, grantor, reqs, applied, pending, doubleApply, staleApply>>

\* The engine stops and opens again: the store is kept, nothing else is.
Restart ==
    /\ cache' = [p \in Principals |-> FALSE]
    /\ pending' = {}
    /\ UNCHANGED <<seq, ver, held, grantor, reqs, applied,
                   useAfterRevoke, doubleApply, staleApply, lastOk>>

Next ==
    \/ \E op \in RowOps, t \in Principals : Issue(op, t)
    \/ \E c \in Principals, k \in 1..MaxReq : Deliver(c, k)
    \/ \E c \in Principals, k \in 1..MaxReq : Check(c, k)
    \/ \E kc \in pending : Commit(kc)
    \/ \E p \in Principals : Use(p)
    \/ Restart

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ seq \in Nat
    /\ ver \in [Principals -> Nat]
    /\ held \in [Principals -> BOOLEAN]
    /\ grantor \in [Principals -> Principals \union {Nobody}]
    /\ applied \subseteq 1..MaxReq
    /\ cache \in [Principals -> BOOLEAN]
    /\ useAfterRevoke \in BOOLEAN
    /\ doubleApply \in BOOLEAN
    /\ staleApply \in BOOLEAN
    /\ lastOk \in BOOLEAN

\* No principal holds the capability unless someone with the right to grant it to them did.
NoUnrightfulHold == \A p \in Principals : held[p] => Rightful(grantor[p], p)

\* A revoked grant is not usable once the revoke has committed.
NoUseAfterRevoke == useAfterRevoke = FALSE

\* A request, replayed however often, is applied at most once.
AtMostOnce == doubleApply = FALSE

\* No request is written against a row that changed after it was made.
NoStaleApply == staleApply = FALSE

=============================================================================
