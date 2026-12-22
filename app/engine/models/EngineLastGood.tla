---------------------------- MODULE EngineLastGood ----------------------------
(***************************************************************************)
(* Roadmap 3.4: a broken script at boot starts the server on the last good *)
(* bundle, kept in the store (app/engine/last_good_bundle.{h,cpp}).         *)
(*                                                                         *)
(* The tree on disk is good (it compiles and passes its own self-checks)   *)
(* or bad. At boot the tree on disk goes live when it is good: it is the   *)
(* candidate, pending until the open succeeds, and only then written to   *)
(* the store as the kept bundle. When it is bad, the kept bundle goes live *)
(* (fallback) and the person is told; with no usable kept bundle nothing   *)
(* is live and the refusal is named. A live reload of a good tree on an    *)
(* open server keeps it too. A crash may come between any two steps: it    *)
(* loses memory, never a committed store record. The kept record is one    *)
(* store record holding the sources and their hash, written in one         *)
(* transaction (keptSrc and keptSum change together).                      *)
(*                                                                         *)
(* Mode "code" is the code. Reversed witnesses:                            *)
(*   "no_fallback"     a bad tree at boot leaves nothing live although a   *)
(*                     kept bundle exists (v2 before this row)              *)
(*   "keep_unchecked"  the tree on disk is made the candidate before it is *)
(*                     checked, so a bad tree can be kept                   *)
(*   "early_keep"      the candidate is kept before the open succeeded      *)
(*   "two_writes"      the sources and their hash are two store writes,    *)
(*                     and a crash between them tears the kept record       *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Good, Bad, Mode

ASSUME Mode \in {"code", "no_fallback", "keep_unchecked", "early_keep", "two_writes"}
ASSUME Good \cap Bad = {}

None == "none"
Trees == Good \cup Bad

VARIABLES
    disk,       \* the tree on disk now
    keptSrc,    \* the kept record's sources (None: no record)
    keptSum,    \* the tree the kept record's hash is of
    booted,     \* boot() ran since the last start
    opened,     \* the open that ran boot() succeeded
    source,     \* where the live bundle came from: "none", "disk" or "kept"
    live,       \* the live bundle
    pending,    \* the candidate: live from disk, not yet kept
    told,       \* what boot told: "nothing", "kept" (started on the kept bundle) or "no_kept" (refused, by name)
    keptEarly   \* ghost: a keep happened before its open succeeded

vars == <<disk, keptSrc, keptSum, booted, opened, source, live, pending, told, keptEarly>>

\* The kept bundle boot can use: a record whose hash is of its own sources.
Kept == IF keptSrc # None /\ keptSrc = keptSum THEN keptSrc ELSE None

TypeOK ==
    /\ disk \in Trees
    /\ keptSrc \in Trees \cup {None}
    /\ keptSum \in Trees \cup {None}
    /\ booted \in BOOLEAN
    /\ opened \in BOOLEAN
    /\ source \in {"none", "disk", "kept"}
    /\ live \in Trees \cup {None}
    /\ pending \in Trees \cup {None}
    /\ told \in {"nothing", "kept", "no_kept"}
    /\ keptEarly \in BOOLEAN

Init ==
    /\ disk \in Trees
    /\ keptSrc = None
    /\ keptSum = None
    /\ booted = FALSE
    /\ opened = FALSE
    /\ source = "none"
    /\ live = None
    /\ pending = None
    /\ told = "nothing"
    /\ keptEarly = FALSE

\* The person (or an AI) edits the tree on disk, at any time.
Edit(t) ==
    /\ t # disk
    /\ disk' = t
    /\ UNCHANGED <<keptSrc, keptSum, booted, opened, source, live, pending, told, keptEarly>>

\* A candidate is only worth keeping when the store does not hold it already.
Candidate(t) == IF t = Kept THEN None ELSE t

Boot ==
    /\ ~booted
    /\ booted' = TRUE
    /\ IF disk \in Good
         THEN /\ live' = disk
              /\ source' = "disk"
              /\ pending' = Candidate(disk)
              /\ told' = "nothing"
       ELSE IF Kept = None \/ Mode = "no_fallback"
         THEN /\ live' = None
              /\ source' = "none"
              /\ pending' = IF Mode = "keep_unchecked" THEN Candidate(disk) ELSE None
              /\ told' = "no_kept"
         ELSE /\ live' = Kept
              /\ source' = "kept"
              /\ pending' = IF Mode = "keep_unchecked" THEN Candidate(disk) ELSE None
              /\ told' = "kept"
    /\ UNCHANGED <<disk, keptSrc, keptSum, opened, keptEarly>>

OpenOk ==
    /\ booted /\ ~opened
    /\ opened' = TRUE
    /\ UNCHANGED <<disk, keptSrc, keptSum, booted, source, live, pending, told, keptEarly>>

\* The candidate is written to the store: one transaction holds the sources and their hash.
Keep ==
    /\ pending # None
    /\ IF Mode = "early_keep" THEN booted ELSE opened
    /\ keptEarly' = (keptEarly \/ ~opened)
    /\ IF Mode = "two_writes"
         THEN /\ keptSrc' = pending
              /\ UNCHANGED <<keptSum, pending>>
         ELSE /\ keptSrc' = pending
              /\ keptSum' = pending
              /\ pending' = None
    /\ UNCHANGED <<disk, booted, opened, source, live, told>>

\* The store write fails (a full disk, an I/O error): nothing is written, the candidate stays pending.
KeepFails ==
    /\ pending # None
    /\ opened
    /\ UNCHANGED vars

\* two_writes only: the second write, the hash.
KeepSum ==
    /\ Mode = "two_writes"
    /\ pending # None
    /\ keptSrc = pending
    /\ keptSum' = pending
    /\ pending' = None
    /\ UNCHANGED <<disk, keptSrc, booted, opened, source, live, told, keptEarly>>

\* A live reload on an open server puts a good tree on disk live, and it becomes the candidate.
Reload ==
    /\ opened
    /\ disk \in Good
    /\ ~(source = "disk" /\ live = disk)
    /\ live' = disk
    /\ source' = "disk"
    /\ pending' = Candidate(disk)
    /\ told' = "nothing"
    /\ UNCHANGED <<disk, keptSrc, keptSum, booted, opened, keptEarly>>

\* A reload of a bad tree changes nothing: the live bundle stays, the error is said.
ReloadRefused ==
    /\ opened
    /\ disk \in Bad
    /\ UNCHANGED vars

\* A crash, or a failed open, at any time: memory is lost, a committed store record is not.
Crash ==
    /\ booted
    /\ booted' = FALSE
    /\ opened' = FALSE
    /\ source' = "none"
    /\ live' = None
    /\ pending' = None
    /\ told' = "nothing"
    /\ UNCHANGED <<disk, keptSrc, keptSum, keptEarly>>

Next ==
    \/ \E t \in Trees : Edit(t)
    \/ Boot
    \/ OpenOk
    \/ Keep
    \/ KeepFails
    \/ KeepSum
    \/ Reload
    \/ ReloadRefused
    \/ Crash

Spec == Init /\ [][Next]_vars

\* Only a bundle that compiled and passed its self-checks is ever kept.
KeptIsGood == keptSrc \in Good \cup {None}

\* Every start finds the kept record whole: its hash is of its own sources.
KeptUsable == ~booted => keptSrc = keptSum

\* Only a good bundle is ever live.
LiveIsGood == live \in Good \cup {None}

\* A candidate is kept only after the open that put it live succeeded.
NoKeepBeforeOpen == ~keptEarly

\* A booted server has a live bundle unless there is no usable kept one.
StartsOnKept == (booted /\ live = None) => Kept = None

\* What boot did is said: started on the kept bundle, or refused for want of one.
ToldTruly ==
    /\ (source = "kept") => (told = "kept")
    /\ (booted /\ live = None) => (told = "no_kept")

\* The candidate is the bundle live from disk.
PendingIsLive == (pending # None) => (pending = live /\ source = "disk")
=============================================================================
