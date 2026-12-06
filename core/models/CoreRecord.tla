------------------------------ MODULE CoreRecord ------------------------------
(***************************************************************************)
(* nexus core, layer 3: durable core record (core/record/record.h).        *)
(* Models atomic locked read-modify-write under record.lock, durable_replace *)
(* and pre-allocated ping-pong slot recovery, ballast ENOSPC survival,      *)
(* 3-deep good_ring[0..2] + step-back, versioned envelope + additive minor *)
(* compatibility, and supervision state invariants.                        *)
(*                                                                         *)
(* Mode "record" is the code. Reversed witnesses (witnesses/):             *)
(*   "nolock"         read-modify-write without record.lock (Mutex,        *)
(*                    NoLostUpdate fail)                                   *)
(*   "nodurable"      non-atomic write leaves torn disk on crash           *)
(*                    (AtomicDurable fails)                                *)
(*   "clobbercorrupt" unreadable disk reset to empty and saved             *)
(*                    (NoClobberUnreadable fails)                          *)
(*   "shunlastgood"   rollback/shun puts last_good into shun               *)
(*                    (LastGoodNotShunned fails)                           *)
(*   "dropheld"       probation transition drops held_processes            *)
(*                    (HeldPreserved fails)                                *)
(*   "badcompat"      reader rejects compatible newer additive minor       *)
(*                    (AdditiveReadable fails)                             *)
(*   "badring"        updates lastGood without maintaining goodRing[1]     *)
(*                    (RingConsistent fails)                               *)
(*   "noballast"      refuses emergency save on ENOSPC without releasing   *)
(*                    ballast (EnospcRollbackSafe fails)                   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS Builds, Procs, HeldIds, Handovers, MaxMinor, MaxCrashes, Mode

ASSUME Mode \in {"record", "nolock", "nodurable", "clobbercorrupt", "shunlastgood",
                 "dropheld", "badcompat", "badring", "noballast"}

None == 0

VARIABLES
    disk,           \* on-disk record + state ("missing", "ok", "torn", "corrupt", "badmajor")
    lockHolder,     \* process holding record.lock, None for unlocked
    pc,             \* [Procs -> {"idle", "writing"}]
    staged,         \* [Procs -> staged disk record while writing]
    opTag,          \* [Procs -> {"none", "shun", "unshun", "upheld", "rmheld", "rollback"}]
    opArg,          \* [Procs -> argument id for ghost tracking]
    committedShun,  \* ghost: shun entries committed and not unshunned
    committedHeld,  \* ghost: held ids registered and not removed
    everUnreadable, \* ghost: disk became corrupt or badmajor
    rejectedCompat, \* ghost: compatible minor > 0 was rejected
    diskFull,       \* whether non-slot allocation currently hits ENOSPC
    ballast,        \* whether emergency ballast file still holds space reserve
    enospcFailed,   \* ghost: emergency save bricked under ENOSPC
    crashes         \* world faults so far

vars == <<disk, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
          everUnreadable, rejectedCompat, diskFull, ballast, enospcFailed, crashes>>

EmptyRec == [
    state |-> "missing", minor |-> 0, lastGood |-> None, goodRing |-> <<>>, shun |-> {},
    probActive |-> FALSE, probCand |-> None, probPrev |-> None, held |-> {}, handover |-> None
]

PushRing(r, b) ==
    LET rest == SelectSeq(r, LAMBDA x : x # b)
        combined == <<b >> \o rest
        cap == IF Len(combined) > 3 THEN 3 ELSE Len(combined)
    IN SubSeq(combined, 1, cap)

PruneRing(r, b, lg) == SelectSeq(r, LAMBDA x : x # b \/ x = lg)
RingSet(r) == {r[i] : i \in 1..Len(r)}

CanRead ==
    /\ disk.state \in {"missing", "ok"}
    /\ ~(Mode = "badcompat" /\ disk.state = "ok" /\ disk.minor > 0)

EnterWrite(p, nextRec, tag, arg) ==
    /\ pc[p] = "idle"
    /\ IF Mode = "nolock" THEN UNCHANGED lockHolder ELSE lockHolder = None /\ lockHolder' = p
    /\ IF disk.state \in {"corrupt", "badmajor"} /\ Mode = "clobbercorrupt"
         THEN TRUE
         ELSE CanRead
    /\ pc' = [pc EXCEPT ![p] = "writing"]
    /\ staged' = [staged EXCEPT ![p] = nextRec]
    /\ opTag' = [opTag EXCEPT ![p] = tag]
    /\ opArg' = [opArg EXCEPT ![p] = arg]
    /\ UNCHANGED <<disk, committedShun, committedHeld, everUnreadable, rejectedCompat,
                   diskFull, ballast, enospcFailed, crashes>>

AcquireSetLastGood(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk
        nextRing == IF Mode = "badring" THEN base.goodRing ELSE PushRing(base.goodRing, b) IN
    /\ ~base.probActive /\ b \notin base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.lastGood = b, !.goodRing = nextRing], "none", None)

AcquireBeginProb(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk IN
    /\ ~base.probActive /\ b # base.lastGood /\ b \notin base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.probActive = TRUE, !.probCand = b, !.probPrev = base.lastGood], "none", None)

AcquireCommitProb(p) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk
        nextHeld == IF Mode = "dropheld" THEN {} ELSE base.held
        nextRing == IF Mode = "badring" THEN base.goodRing ELSE PushRing(base.goodRing, base.probCand) IN
    /\ base.probActive /\ base.probCand \notin base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.lastGood = base.probCand, !.goodRing = nextRing,
                                  !.probActive = FALSE, !.probCand = None, !.probPrev = None, !.held = nextHeld], "none", None)

AcquireRollbackProb(p) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk
        shunId == IF Mode = "shunlastgood" /\ base.lastGood # None THEN base.lastGood ELSE base.probCand
        nextHeld == IF Mode = "dropheld" THEN {} ELSE base.held
        nextRing == PruneRing(base.goodRing, shunId, base.lastGood) IN
    /\ base.probActive
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.shun = base.shun \cup {shunId},
                                  !.goodRing = nextRing, !.probActive = FALSE, !.probCand = None,
                                  !.probPrev = None, !.held = nextHeld], "rollback", shunId)

AcquireStepBackRing(p) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk
        fail == IF Len(base.goodRing) > 0 THEN Head(base.goodRing) ELSE base.lastGood
        rest == IF Len(base.goodRing) > 1 THEN Tail(base.goodRing) ELSE <<>>
        nextLg == IF Len(rest) > 0 THEN Head(rest) ELSE None IN
    /\ ~base.probActive /\ fail # None
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.goodRing = rest, !.lastGood = nextLg,
                                  !.shun = base.shun \cup {fail}], "rollback", fail)

AcquireShun(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk
        nextRing == PruneRing(base.goodRing, b, base.lastGood) IN
    /\ (Mode = "shunlastgood" \/ b # base.lastGood)
    /\ (~base.probActive \/ b # base.probCand)
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.shun = base.shun \cup {b}, !.goodRing = nextRing], "shun", b)

AcquireUnshun(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk IN
    /\ b \in base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.shun = base.shun \ {b}], "unshun", b)

AcquireUpsertHeld(p, h) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk IN
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.held = base.held \cup {h}], "upheld", h)

AcquireRemoveHeld(p, h) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk IN
    /\ h \in base.held
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.held = base.held \ {h}], "rmheld", h)

AcquireSetHandover(p, x) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk IN
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.handover = x], "none", None)

AcquireTakeHandover(p) ==
    LET base == IF disk.state \in {"missing", "corrupt", "badmajor"} THEN EmptyRec ELSE disk IN
    /\ base.handover # None
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.handover = None], "none", None)

WriteCommit(p) ==
    /\ pc[p] = "writing"
    /\ IF diskFull /\ Mode = "noballast"
         THEN /\ enospcFailed' = TRUE
              /\ UNCHANGED <<disk, committedShun, committedHeld, diskFull, ballast>>
         ELSE /\ disk' = staged[p]
              /\ ballast' = IF diskFull THEN FALSE ELSE ballast
              /\ diskFull' = FALSE
              /\ enospcFailed' = enospcFailed
              /\ committedShun' = CASE opTag[p] \in {"shun", "rollback"} -> committedShun \cup {opArg[p]}
                                    [] opTag[p] = "unshun"               -> committedShun \ {opArg[p]}
                                    [] OTHER                             -> committedShun
              /\ committedHeld' = CASE opTag[p] = "upheld" -> committedHeld \cup {opArg[p]}
                                    [] opTag[p] = "rmheld" -> committedHeld \ {opArg[p]}
                                    [] OTHER               -> committedHeld
    /\ pc' = [pc EXCEPT ![p] = "idle"]
    /\ staged' = [staged EXCEPT ![p] = EmptyRec]
    /\ opTag' = [opTag EXCEPT ![p] = "none"]
    /\ opArg' = [opArg EXCEPT ![p] = None]
    /\ lockHolder' = IF lockHolder = p THEN None ELSE lockHolder
    /\ UNCHANGED <<everUnreadable, rejectedCompat, crashes>>

WriteCrash(p) ==
    /\ pc[p] = "writing" /\ crashes < MaxCrashes
    /\ disk' = IF Mode = "nodurable" THEN [disk EXCEPT !.state = "torn"] ELSE disk
    /\ pc' = [pc EXCEPT ![p] = "idle"]
    /\ staged' = [staged EXCEPT ![p] = EmptyRec]
    /\ opTag' = [opTag EXCEPT ![p] = "none"]
    /\ opArg' = [opArg EXCEPT ![p] = None]
    /\ lockHolder' = IF lockHolder = p THEN None ELSE lockHolder
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<committedShun, committedHeld, everUnreadable, rejectedCompat, diskFull, ballast, enospcFailed>>

ExternalDiskFill ==
    /\ ~diskFull /\ (ballast \/ Mode = "noballast") /\ crashes < MaxCrashes
    /\ diskFull' = TRUE
    /\ UNCHANGED <<disk, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, ballast, enospcFailed, crashes>>

ExternalUpgradeMinor ==
    /\ lockHolder = None /\ \A p \in Procs : pc[p] = "idle"
    /\ disk.state = "ok" /\ disk.minor < MaxMinor
    /\ disk' = [disk EXCEPT !.minor = disk.minor + 1]
    /\ UNCHANGED <<lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, diskFull, ballast, enospcFailed, crashes>>

RejectCompat ==
    /\ Mode = "badcompat" /\ disk.state = "ok" /\ disk.minor > 0 /\ ~rejectedCompat
    /\ rejectedCompat' = TRUE
    /\ UNCHANGED <<disk, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, diskFull, ballast, enospcFailed, crashes>>

ExternalCorrupt(kind) ==
    /\ kind \in {"corrupt", "badmajor"}
    /\ lockHolder = None /\ \A p \in Procs : pc[p] = "idle"
    /\ disk.state = "ok" /\ crashes < MaxCrashes
    /\ disk' = [disk EXCEPT !.state = kind]
    /\ everUnreadable' = TRUE
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   rejectedCompat, diskFull, ballast, enospcFailed>>

Init ==
    /\ disk = EmptyRec
    /\ lockHolder = None
    /\ pc = [p \in Procs |-> "idle"]
    /\ staged = [p \in Procs |-> EmptyRec]
    /\ opTag = [p \in Procs |-> "none"]
    /\ opArg = [p \in Procs |-> None]
    /\ committedShun = {}
    /\ committedHeld = {}
    /\ everUnreadable = FALSE
    /\ rejectedCompat = FALSE
    /\ diskFull = FALSE
    /\ ballast = IF Mode = "noballast" THEN FALSE ELSE TRUE
    /\ enospcFailed = FALSE
    /\ crashes = 0

Next ==
    \/ \E p \in Procs :
        \/ \E b \in Builds : AcquireSetLastGood(p, b) \/ AcquireBeginProb(p, b) \/ AcquireShun(p, b) \/ AcquireUnshun(p, b)
        \/ \E h \in HeldIds : AcquireUpsertHeld(p, h) \/ AcquireRemoveHeld(p, h)
        \/ \E x \in Handovers : AcquireSetHandover(p, x)
        \/ AcquireCommitProb(p) \/ AcquireRollbackProb(p) \/ AcquireStepBackRing(p) \/ AcquireTakeHandover(p)
        \/ WriteCommit(p) \/ WriteCrash(p)
    \/ ExternalDiskFill
    \/ ExternalUpgradeMinor
    \/ RejectCompat
    \/ ExternalCorrupt("corrupt") \/ ExternalCorrupt("badmajor")

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------

TypeOK ==
    /\ disk.state \in {"missing", "ok", "torn", "corrupt", "badmajor"}
    /\ disk.minor \in 0..MaxMinor
    /\ disk.lastGood \in Builds \cup {None}
    /\ Len(disk.goodRing) <= 3 /\ RingSet(disk.goodRing) \subseteq Builds
    /\ disk.shun \subseteq Builds
    /\ disk.probActive \in BOOLEAN
    /\ disk.probCand \in Builds \cup {None}
    /\ disk.probPrev \in Builds \cup {None}
    /\ disk.held \subseteq HeldIds
    /\ disk.handover \in Handovers \cup {None}
    /\ lockHolder \in Procs \cup {None}
    /\ pc \in [Procs -> {"idle", "writing"}]
    /\ diskFull \in BOOLEAN /\ ballast \in BOOLEAN /\ enospcFailed \in BOOLEAN
    /\ crashes \in 0..MaxCrashes

Mutex == Cardinality({p \in Procs : pc[p] = "writing"}) <= 1
AtomicDurable == disk.state # "torn"
NoClobberUnreadable == everUnreadable => disk.state \in {"corrupt", "badmajor"}
LastGoodNotShunned == disk.state = "ok" => (disk.lastGood = None \/ disk.lastGood \notin disk.shun)
RingConsistent == disk.state = "ok" =>
    /\ (disk.lastGood = None => disk.goodRing = <<>>)
    /\ (disk.lastGood # None => (Len(disk.goodRing) >= 1 /\ Head(disk.goodRing) = disk.lastGood))
    /\ \A i \in 1..Len(disk.goodRing) : disk.goodRing[i] \notin disk.shun
ProbationDisjoint ==
    disk.state = "ok" =>
        /\ (disk.probActive => (disk.probCand # None /\ disk.probCand # disk.lastGood /\ disk.probCand \notin disk.shun /\ disk.probPrev = disk.lastGood))
        /\ (~disk.probActive => (disk.probCand = None /\ disk.probPrev = None))
NoLostUpdate == (disk.state = "ok" /\ \A p \in Procs : pc[p] = "idle") => (committedShun \subseteq disk.shun)
HeldPreserved == (disk.state = "ok" /\ \A p \in Procs : pc[p] = "idle") => (committedHeld \subseteq disk.held)
AdditiveReadable == ~rejectedCompat
EnospcRollbackSafe == ~enospcFailed
=============================================================================
