---------------------------- MODULE AppEdgesPushGuard ----------------------------
(***************************************************************************)
(* The push guard's object-store layout (app/edges/git.cpp GitEngine::push). *)
(*                                                                         *)
(* One property: every commit object the remote gains from a push was read *)
(* by the guard with its true identity (PushedSubsetChecked).              *)
(*                                                                         *)
(* Stores, as the code lays them out:                                      *)
(*   ws        the AI's workspace: sha -> the bytes stored under that sha.  *)
(*             The AI may rewrite them at any moment (a loose object or a  *)
(*             forged idx/midx), and may write .git/shallow.               *)
(*   copy      the engine's copy of the remote's branches, fetched from    *)
(*             the remote (hashed on receipt).                             *)
(*   ingested  the scratch's own store: what the one fetch out of the      *)
(*             workspace delivered, named by hash (index-pack --strict).   *)
(*   remote    the remote's commits; remoteHeads its branch tips.          *)
(*                                                                         *)
(* Commits: c0 <- g <- p <- s, g <- t (a clean twin of p), g <- q.         *)
(* g is Glenn's (guarded) and on the remote as branch wip until he deletes *)
(* it; p is a guarded commit the AI made. The AI pushes s or q.            *)
(*                                                                         *)
(* Design axes (constants):                                                *)
(*   GuardScope  "revlist": rev-list <pinned> --not <heads> inside the     *)
(*               scratch (this design); "ingested": only the ingested pack *)
(*               (23b16896); "walkws": a walk whose objects are read live  *)
(*               from the workspace through alternates (15e14a16/fc9622e3). *)
(*   CopyReuse   the copy is kept across pushes and never pruned.          *)
(*   AtomicLease the push leases every remote head the guard saw, atomic. *)
(*                                                                         *)
(* Assumed here, enforced by the code beneath: Guard reads every commit in *)
(* its set with its true identity. The read (edges/commit_identity.h) is   *)
(* stateless, so it is checked by tests and fuzzing, not by this model:   *)
(* plain rev-list into a file, its line count equal to rev-list --count,  *)
(* cat-file --batch into a file, each object a commit hashing back to its *)
(* name, its header parsed as bytes (one author, one committer, UTF-8     *)
(* only); nothing passes through the job log ring. A read that is not   *)
(* whole refuses, which is the model's "readable" being false.           *)
(***************************************************************************)
EXTENDS FiniteSets, TLC

CONSTANTS GuardScope, CopyReuse, AtomicLease

None == "none"
Commits == {"c0", "g", "p", "t", "s", "q"}
Parent == [c \in Commits |->
             CASE c = "c0" -> None
               [] c = "g"  -> "c0"
               [] c = "p"  -> "g"
               [] c = "t"  -> "g"
               [] c = "s"  -> "p"
               [] c = "q"  -> "g"]
Guarded == {"g", "p"}

\* Commits reached from x by following f, stopping before any commit in Stop.
RECURSIVE ReachVia(_, _, _)
ReachVia(x, f, Stop) ==
    IF x = None \/ x \in Stop THEN {} ELSE {x} \cup ReachVia(f[x], f, Stop)

TrueReach(heads) == UNION {ReachVia(h, Parent, {}) : h \in heads}

VARIABLES remote, remoteHeads, ws, shallow, copy, H, ingested, checked, pushed, phase, pinned, deleted

vars == <<remote, remoteHeads, ws, shallow, copy, H, ingested, checked, pushed, phase, pinned, deleted>>

Init ==
    /\ remote = {"c0", "g"}
    /\ remoteHeads = {"c0", "g"}
    /\ ws = [c \in Commits |-> c]
    /\ shallow = {}
    \* A reused copy already holds what an earlier push fetched.
    /\ copy = IF CopyReuse THEN {"c0", "g"} ELSE {}
    /\ H = {}
    /\ ingested = {}
    /\ checked = {}
    /\ pushed = {}
    /\ phase = "start"
    /\ pinned \in {"s", "q"}
    /\ deleted = FALSE

Live == phase \notin {"done", "refused", "aborted"}

\* The AI rewrites the bytes stored under p (real p or the twin t) and/or its shallow file, at any moment.
AIWrite ==
    /\ Live
    /\ \E v \in {"p", "t"}, sh \in SUBSET {pinned}:
          /\ <<v, sh>> /= <<ws["p"], shallow>>
          /\ ws' = [ws EXCEPT !["p"] = v]
          /\ shallow' = sh
    /\ UNCHANGED <<remote, remoteHeads, copy, H, ingested, checked, pushed, phase, pinned, deleted>>

\* Glenn deletes wip on the remote, which then collects its unreachable objects.
RemoteDelete ==
    /\ Live
    /\ ~deleted
    /\ deleted' = TRUE
    /\ remoteHeads' = remoteHeads \ {"g"}
    /\ remote' = TrueReach(remoteHeads \ {"g"})
    /\ UNCHANGED <<ws, shallow, copy, H, ingested, checked, pushed, phase, pinned>>

\* The engine fetches the remote's branches into its copy; H is the heads it saw.
Copy ==
    /\ phase = "start"
    /\ copy' = IF CopyReuse THEN copy \cup TrueReach(remoteHeads) ELSE TrueReach(remoteHeads)
    /\ H' = remoteHeads
    /\ phase' = "copied"
    /\ UNCHANGED <<remote, remoteHeads, ws, shallow, ingested, checked, pushed, pinned, deleted>>

\* Workspace parents as the workspace's upload-pack sees them: the stored bytes' parent, cut at its shallow file.
WsParent == [x \in Commits |-> IF x \in shallow THEN None ELSE Parent[ws[x]]]

\* One fetch of <pinned> out of the workspace into the scratch. Negotiation offers the copy's refs (H) as haves, so
\* the workspace sends what <pinned> reaches short of them, cut at its own shallow file. Each object is named by the
\* hash of the bytes received, so the fetch succeeds only if <pinned> itself arrived. (git accepts the tip even when
\* the workspace's shallow file left its parents out; the guard below is what notices a missing commit.)
Ingest ==
    /\ phase = "copied"
    /\ IF GuardScope = "walkws"
          THEN /\ phase' = "ingested"            \* no ingest: the scratch borrows the workspace itself
               /\ UNCHANGED ingested
          ELSE LET shipped == ReachVia(pinned, WsParent, TrueReach(H))
                   stored == {ws[x] : x \in shipped}
                   ok == pinned \in stored
               IN /\ phase' = IF ok THEN "ingested" ELSE "refused"
                  /\ ingested' = IF ok THEN stored ELSE {}
    /\ UNCHANGED <<remote, remoteHeads, ws, shallow, copy, H, checked, pushed, pinned, deleted>>

\* The guard: which commits it reads, and through which store.
Guard ==
    /\ phase = "ingested"
    /\ CASE GuardScope = "revlist" ->
              \* read from scratch + copy (true bytes); a commit missing there cannot be read, and refuses
              LET set == ReachVia(pinned, Parent, TrueReach(H))
                  readable == set \subseteq ingested \cup copy
              IN /\ checked' = IF readable THEN set ELSE {}
                 /\ phase' = IF readable /\ set \cap Guarded = {} THEN "guarded" ELSE "refused"
         [] GuardScope = "ingested" ->
              /\ checked' = ingested
              /\ phase' = IF ingested \cap Guarded = {} THEN "guarded" ELSE "refused"
         [] GuardScope = "walkws" ->
              LET walk == ReachVia(pinned, [x \in Commits |-> Parent[ws[x]]], TrueReach(H))
                  seen == {ws[x] : x \in walk}
              IN /\ checked' = {x \in walk : ws[x] = x}            \* only an unswapped object shows its identity
                 /\ phase' = IF seen \cap Guarded = {} THEN "guarded" ELSE "refused"
    /\ UNCHANGED <<remote, remoteHeads, ws, shallow, copy, H, ingested, pushed, pinned, deleted>>

\* git push: pack-objects sends what <pinned> reaches in the push's store, stopping at advertised heads it has; the
\* remote accepts a pack only if every commit's parent is then present.
Push ==
    /\ phase = "guarded"
    /\ LET live == GuardScope = "walkws"
           storeSet == IF live THEN Commits ELSE ingested \cup copy
           par == IF live THEN [x \in Commits |-> Parent[ws[x]]] ELSE Parent
           stop == TrueReach(remoteHeads \cap storeSet)
           names == ReachVia(pinned, par, stop)
           sent == IF live THEN {ws[x] : x \in names} ELSE names
           complete == names \subseteq storeSet
           accepted == \A c \in sent : Parent[c] = None \/ Parent[c] \in remote \cup sent
           gained == sent \ remote
       IN IF (AtomicLease /\ ~(H \subseteq remoteHeads)) \/ ~complete \/ ~accepted
             THEN /\ phase' = "aborted"
                  /\ UNCHANGED <<remote, pushed>>
             ELSE /\ pushed' = gained
                  /\ remote' = remote \cup gained
                  /\ phase' = "done"
    /\ UNCHANGED <<remoteHeads, ws, shallow, copy, H, ingested, checked, pinned, deleted>>

Next == AIWrite \/ RemoteDelete \/ Copy \/ Ingest \/ Guard \/ Push

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ remote \subseteq Commits /\ remoteHeads \subseteq Commits
    /\ ws \in [Commits -> Commits] /\ shallow \subseteq Commits
    /\ copy \subseteq Commits /\ H \subseteq Commits
    /\ ingested \subseteq Commits /\ checked \subseteq Commits /\ pushed \subseteq Commits
    /\ phase \in {"start", "copied", "ingested", "guarded", "refused", "aborted", "done"}

PushedSubsetChecked == pushed \subseteq checked

\* Not a safety property: witnesses/WAppEdgesPushGuardCanPush.cfg expects it violated, which shows a clean push
\* (q while wip is on the remote) does succeed under this design, so PushedSubsetChecked is not held vacuously.
NothingEverPushed == pushed = {}
=============================================================================
