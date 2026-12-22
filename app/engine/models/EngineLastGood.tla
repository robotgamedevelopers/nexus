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
(* transaction (keptSrc and keptSum change together). An upgrade may come  *)
(* while the server is down: this build then refuses the kept bundle       *)
(* (keptCompiles is FALSE), and a boot that needs it is refused by name.   *)
(* An empty scripts tree is a bad tree here: the compiler refuses a bundle *)
(* with no module. A record kept for another scripts root is read as no    *)
(* record (unit-tested; the walk keeps one root). With no usable kept      *)
(* bundle, boot starts on the packaged scripts built into the server (the  *)
(* floor "p", compiled and self-checked by CI on every pull request).      *)
(*                                                                         *)
(* Mode "code" is the code. Reversed witnesses:                            *)
(*   "no_fallback"     a bad tree at boot skips the kept bundle (the floor  *)
(*                     is taken although a usable kept bundle exists)       *)
(*   "no_packaged"     no floor: a bad tree with no usable kept bundle      *)
(*                     leaves nothing live (v2 before the floor)            *)
(*   "keep_unchecked"  the tree on disk is made the candidate before it is *)
(*                     checked, so a bad tree can be kept                   *)
(*   "early_keep"      the candidate is kept before the open succeeded      *)
(*   "two_writes"      the sources and their hash are two store writes,    *)
(*                     and a crash between them tears the kept record       *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Good, Bad, Mode

ASSUME Mode \in {"code", "no_fallback", "no_packaged", "keep_unchecked", "early_keep", "two_writes"}
ASSUME Good \cap Bad = {}

None == "none"
Trees == Good \cup Bad
Packaged == "p"   \* the release's scripts built into the server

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
    keptCompiles, \* this build compiles the kept record (FALSE after an upgrade that refuses it)
    keptEarly   \* ghost: a keep happened before its open succeeded

vars == <<disk, keptSrc, keptSum, booted, opened, source, live, pending, told, keptCompiles, keptEarly>>

\* The kept record boot reads: one whose hash is of its own sources.
Kept == IF keptSrc # None /\ keptSrc = keptSum THEN keptSrc ELSE None
\* The kept bundle boot can start on: a whole record this build compiles.
Usable == IF Kept # None /\ keptCompiles THEN Kept ELSE None

TypeOK ==
    /\ disk \in Trees
    /\ keptSrc \in Trees \cup {None}
    /\ keptSum \in Trees \cup {None}
    /\ booted \in BOOLEAN
    /\ opened \in BOOLEAN
    /\ source \in {"none", "disk", "kept", "packaged"}
    /\ live \in Trees \cup {Packaged, None}
    /\ pending \in Trees \cup {None}
    /\ told \in {"nothing", "kept", "packaged", "no_kept"}
    /\ keptCompiles \in BOOLEAN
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
    /\ keptCompiles = TRUE
    /\ keptEarly = FALSE

\* The person (or an AI) edits the tree on disk, at any time.
Edit(t) ==
    /\ t # disk
    /\ disk' = t
    /\ UNCHANGED <<keptSrc, keptSum, booted, opened, source, live, pending, told, keptCompiles, keptEarly>>

\* A candidate is only worth keeping when the store does not hold it already, as a bundle this build compiles.
Candidate(t) == IF t = Usable THEN None ELSE t

\* An upgrade while the server is down: this build no longer compiles the kept record.
Upgrade ==
    /\ ~booted
    /\ Kept # None
    /\ keptCompiles
    /\ keptCompiles' = FALSE
    /\ UNCHANGED <<disk, keptSrc, keptSum, booted, opened, source, live, pending, told, keptEarly>>

Boot ==
    /\ ~booted
    /\ booted' = TRUE
    /\ IF disk \in Good
         THEN /\ live' = disk
              /\ source' = "disk"
              /\ pending' = Candidate(disk)
              /\ told' = "nothing"
       ELSE IF (Usable = None \/ Mode = "no_fallback") /\ Mode = "no_packaged"
         THEN /\ live' = None
              /\ source' = "none"
              /\ pending' = IF Mode = "keep_unchecked" THEN Candidate(disk) ELSE None
              /\ told' = "no_kept"
       ELSE IF Usable = None \/ Mode = "no_fallback"
         THEN /\ live' = Packaged
              /\ source' = "packaged"
              /\ pending' = IF Mode = "keep_unchecked" THEN Candidate(disk) ELSE None
              /\ told' = "packaged"
         ELSE /\ live' = Usable
              /\ source' = "kept"
              /\ pending' = IF Mode = "keep_unchecked" THEN Candidate(disk) ELSE None
              /\ told' = "kept"
    /\ UNCHANGED <<disk, keptSrc, keptSum, opened, keptCompiles, keptEarly>>

OpenOk ==
    /\ booted /\ ~opened
    /\ opened' = TRUE
    /\ UNCHANGED <<disk, keptSrc, keptSum, booted, source, live, pending, told, keptCompiles, keptEarly>>

\* The candidate is written to the store: one transaction holds the sources and their hash.
Keep ==
    /\ pending # None
    /\ IF Mode = "early_keep" THEN booted ELSE opened
    /\ keptEarly' = (keptEarly \/ ~opened)
    /\ keptCompiles' = TRUE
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
    /\ UNCHANGED <<disk, keptSrc, booted, opened, source, live, told, keptCompiles, keptEarly>>

\* A live reload on an open server puts a good tree on disk live, and it becomes the candidate.
Reload ==
    /\ opened
    /\ disk \in Good
    /\ ~(source = "disk" /\ live = disk)
    /\ live' = disk
    /\ source' = "disk"
    /\ pending' = Candidate(disk)
    /\ told' = "nothing"
    /\ UNCHANGED <<disk, keptSrc, keptSum, booted, opened, keptCompiles, keptEarly>>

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
    /\ UNCHANGED <<disk, keptSrc, keptSum, keptCompiles, keptEarly>>

Next ==
    \/ \E t \in Trees : Edit(t)
    \/ Upgrade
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

\* Only a good bundle, or the packaged floor, is ever live.
LiveIsGood == live \in Good \cup {Packaged, None}

\* A candidate is kept only after the open that put it live succeeded.
NoKeepBeforeOpen == ~keptEarly

\* A booted server always has a live bundle: the tree on disk, the kept bundle, or the packaged floor.
StartsLive == booted => live # None

\* The floor is taken only when there is no kept bundle this build can use: none, torn, or refused after an upgrade.
PrefersKept == (source = "packaged") => Usable = None

\* What boot did is said: started on the kept bundle, or on the packaged floor, naming why.
ToldTruly ==
    /\ (source = "kept") => (told = "kept" /\ live = Usable)
    /\ (source = "packaged") => (told = "packaged" /\ live = Packaged)
    /\ (booted /\ live = None) => (told = "no_kept" /\ Usable = None)

\* The candidate is the bundle live from disk.
PendingIsLive == (pending # None) => (pending = live /\ source = "disk")
=============================================================================
