------------------------------ MODULE CoreRecord ------------------------------
(***************************************************************************)
(* nexus core, layer 3: durable core record (core/record/record.h).        *)
(* Models atomic locked read-modify-write under record.lock, the two       *)
(* pre-allocated ping-pong slots as they lie on disk (each empty, valid    *)
(* with its generation, or corrupt; record.cpp's load_unlocked picks the   *)
(* valid one with the larger generation, and persist writes the other one, *)
(* in place), torn slot writes, ballast ENOSPC survival, 3-deep            *)
(* good_ring[0..2] + step-back, versioned envelope + additive minor        *)
(* compatibility, and supervision state invariants. `disk` is what a load  *)
(* returns from the slots.                                                 *)
(*                                                                         *)
(* Mode "record" is the code. Reversed witnesses (witnesses/):             *)
(*   "nolock"         read-modify-write without record.lock (Mutex,        *)
(*                    NoLostUpdate fail)                                   *)
(*   "nodurable"      the write goes over the slot that holds the record:  *)
(*                    a torn write loses it (AtomicDurable fails)          *)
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
(*   "tornfirstbrick" one slot corrupt and the other empty is unreadable:  *)
(*                    a fresh install's torn first write bricks it (the    *)
(*                    old load_unlocked; FirstTearReadable fails)          *)
(*   "regrowfull"     every start grows the ballast back, a full disk too, *)
(*                    and the start fails (the old init_survival_storage   *)
(*                    and core run; StartSurvivesFullDisk fails)           *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS Builds, Procs, HeldIds, Handovers, MaxMinor, MaxCrashes, MaxGen, Mode

ASSUME Mode \in {"record", "nolock", "nodurable", "clobbercorrupt", "shunlastgood",
                 "dropheld", "badcompat", "badring", "noballast", "tornfirstbrick", "regrowfull", "resetfull"}

None == 0

VARIABLES
    slotA,          \* record.slot.a: [kind |-> "empty" | "valid" | "corrupt", gen |-> its generation, rec |-> record]
    slotB,          \* record.slot.b, the same
    lockHolder,     \* process holding record.lock, None for unlocked
    pc,             \* [Procs -> {"idle", "writing"}]
    staged,         \* [Procs -> staged disk record while writing]
    opTag,          \* [Procs -> {"none", "shun", "unshun", "upheld", "rmheld", "rollback"}]
    opArg,          \* [Procs -> argument id for ghost tracking]
    committedShun,  \* ghost: shun entries committed and not unshunned
    committedHeld,  \* ghost: held ids registered and not removed
    everUnreadable, \* ghost: the record became unreadable from outside
    rejectedCompat, \* ghost: compatible minor > 0 was rejected
    diskFull,       \* whether non-slot allocation currently hits ENOSPC
    ballast,        \* whether emergency ballast file still holds space reserve
    enospcFailed,   \* ghost: emergency save bricked under ENOSPC
    crashes,        \* world faults so far
    lastCommitted,  \* ghost: the record the last finished write wrote (or a minor upgrade, or a reset left)
    startFailed,     \* ghost: a start failed growing the ballast back on a full disk
    resetFailed     \* H1: reset_storage failed on ENOSPC / oversized corrupt slot (Mode "resetfull" only)

vars == <<slotA, slotB, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
          everUnreadable, rejectedCompat, diskFull, ballast, enospcFailed, crashes, lastCommitted, startFailed, resetFailed>>

EmptyRec == [
    state |-> "missing", minor |-> 0, lastGood |-> None, goodRing |-> <<>>, shun |-> {},
    probActive |-> FALSE, probCand |-> None, probPrev |-> None, held |-> {}, handover |-> None
]

EmptySlot == [kind |-> "empty", gen |-> 0, rec |-> EmptyRec]
TornSlot == [kind |-> "corrupt", gen |-> 0, rec |-> EmptyRec]
Unreadable == [EmptyRec EXCEPT !.state = "corrupt"]

\* The slot a load reads: the valid one with the larger generation, b on a tie (load_unlocked's pick_b).
Valid(sl) == sl.kind = "valid"
Active == IF Valid(slotB) /\ (~Valid(slotA) \/ slotB.gen >= slotA.gen) THEN "b"
          ELSE IF Valid(slotA) THEN "a" ELSE "none"
MaxValidGen == CASE Active = "a" -> slotA.gen [] Active = "b" -> slotB.gen [] OTHER -> 0

\* What a load returns. No valid slot: both corrupt is unreadable; one corrupt and the other empty is a first write
\* that never finished, so no record yet (Mode "tornfirstbrick", the old code: unreadable); else no record yet.
disk ==
    CASE Active = "a" -> slotA.rec
      [] Active = "b" -> slotB.rec
      [] slotA.kind = "corrupt" /\ slotB.kind = "corrupt" -> Unreadable
      [] (slotA.kind = "corrupt" \/ slotB.kind = "corrupt") /\ Mode = "tornfirstbrick" -> Unreadable
      [] OTHER -> EmptyRec

\* The slot a write goes to (persist): the one not holding the record; with none valid, the one not corrupt (a torn
\* first write is kept until the write after). Mode "nodurable" writes over the record itself.
Target ==
    IF Mode = "nodurable" THEN (IF Active = "b" THEN "b" ELSE "a")
    ELSE CASE Active = "a" -> "b"
           [] Active = "b" -> "a"
           [] slotA.kind = "corrupt" -> "b"
           [] OTHER -> "a"

WriteSlot(sl) ==
    /\ slotA' = IF Target = "a" THEN sl ELSE slotA
    /\ slotB' = IF Target = "b" THEN sl ELSE slotB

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
    /\ IF disk.state = "corrupt" /\ Mode = "clobbercorrupt"
         THEN TRUE
         ELSE CanRead
    /\ pc' = [pc EXCEPT ![p] = "writing"]
    /\ staged' = [staged EXCEPT ![p] = nextRec]
    /\ opTag' = [opTag EXCEPT ![p] = tag]
    /\ opArg' = [opArg EXCEPT ![p] = arg]
    /\ UNCHANGED <<slotA, slotB, committedShun, committedHeld, everUnreadable, rejectedCompat,
                   diskFull, ballast, enospcFailed, crashes, lastCommitted, startFailed, resetFailed>>

AcquireSetLastGood(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk
        nextRing == IF Mode = "badring" THEN base.goodRing ELSE PushRing(base.goodRing, b) IN
    /\ ~base.probActive /\ b \notin base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.lastGood = b, !.goodRing = nextRing], "none", None)

AcquireBeginProb(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk IN
    /\ ~base.probActive /\ b # base.lastGood /\ b \notin base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.probActive = TRUE, !.probCand = b, !.probPrev = base.lastGood], "none", None)

AcquireCommitProb(p) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk
        nextHeld == IF Mode = "dropheld" THEN {} ELSE base.held
        nextRing == IF Mode = "badring" THEN base.goodRing ELSE PushRing(base.goodRing, base.probCand) IN
    /\ base.probActive /\ base.probCand \notin base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.lastGood = base.probCand, !.goodRing = nextRing,
                                  !.probActive = FALSE, !.probCand = None, !.probPrev = None, !.held = nextHeld], "none", None)

AcquireRollbackProb(p) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk
        shunId == IF Mode = "shunlastgood" /\ base.lastGood # None THEN base.lastGood ELSE base.probCand
        nextHeld == IF Mode = "dropheld" THEN {} ELSE base.held
        nextRing == PruneRing(base.goodRing, shunId, base.lastGood) IN
    /\ base.probActive
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.shun = base.shun \cup {shunId},
                                  !.goodRing = nextRing, !.probActive = FALSE, !.probCand = None,
                                  !.probPrev = None, !.held = nextHeld], "rollback", shunId)

AcquireStepBackRing(p) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk
        fail == IF Len(base.goodRing) > 0 THEN Head(base.goodRing) ELSE base.lastGood
        rest == IF Len(base.goodRing) > 1 THEN Tail(base.goodRing) ELSE <<>>
        nextLg == IF Len(rest) > 0 THEN Head(rest) ELSE None IN
    /\ ~base.probActive /\ fail # None
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.goodRing = rest, !.lastGood = nextLg,
                                  !.shun = base.shun \cup {fail}], "rollback", fail)

AcquireShun(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk
        nextRing == PruneRing(base.goodRing, b, base.lastGood) IN
    /\ (Mode = "shunlastgood" \/ b # base.lastGood)
    /\ (~base.probActive \/ b # base.probCand)
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.shun = base.shun \cup {b}, !.goodRing = nextRing], "shun", b)

AcquireUnshun(p, b) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk IN
    /\ b \in base.shun
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.shun = base.shun \ {b}], "unshun", b)

AcquireUpsertHeld(p, h) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk IN
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.held = base.held \cup {h}], "upheld", h)

AcquireRemoveHeld(p, h) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk IN
    /\ h \in base.held
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.held = base.held \ {h}], "rmheld", h)

AcquireSetHandover(p, x) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk IN
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.handover = x], "none", None)

AcquireTakeHandover(p) ==
    LET base == IF disk.state \in {"missing", "corrupt"} THEN EmptyRec ELSE disk IN
    /\ base.handover # None
    /\ EnterWrite(p, [base EXCEPT !.state = "ok", !.minor = 0, !.handover = None], "none", None)

\* The write finishes: a whole frame, the next generation, in the target slot.
WriteCommit(p) ==
    /\ pc[p] = "writing"
    /\ IF diskFull /\ Mode = "noballast"
         THEN /\ enospcFailed' = TRUE
              /\ UNCHANGED <<slotA, slotB, committedShun, committedHeld, diskFull, ballast, lastCommitted>>
         ELSE /\ WriteSlot([kind |-> "valid", gen |-> MaxValidGen + 1, rec |-> staged[p]])
              /\ lastCommitted' = staged[p]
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
    /\ UNCHANGED <<everUnreadable, rejectedCompat, crashes, startFailed, resetFailed>>

\* The power fails part way through the write: the target slot holds part of the new frame over the old one, which
\* the next load finds corrupt.
WriteCrash(p) ==
    /\ pc[p] = "writing" /\ crashes < MaxCrashes
    /\ WriteSlot(TornSlot)
    /\ pc' = [pc EXCEPT ![p] = "idle"]
    /\ staged' = [staged EXCEPT ![p] = EmptyRec]
    /\ opTag' = [opTag EXCEPT ![p] = "none"]
    /\ opArg' = [opArg EXCEPT ![p] = None]
    /\ lockHolder' = IF lockHolder = p THEN None ELSE lockHolder
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<committedShun, committedHeld, everUnreadable, rejectedCompat, diskFull, ballast, enospcFailed,
                   lastCommitted, startFailed, resetFailed>>

ExternalDiskFill ==
    /\ ~diskFull /\ (ballast \/ Mode = "noballast") /\ crashes < MaxCrashes
    /\ diskFull' = TRUE
    /\ UNCHANGED <<slotA, slotB, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, ballast, enospcFailed, crashes, lastCommitted, startFailed, resetFailed>>

\* The disk fills again after the ballast was given up for a save.
ExternalDiskRefill ==
    /\ ~diskFull /\ ~ballast
    /\ diskFull' = TRUE
    /\ UNCHANGED <<slotA, slotB, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, ballast, enospcFailed, crashes, lastCommitted, startFailed, resetFailed>>

\* Space is freed (a person deletes files).
ExternalDiskFreed ==
    /\ diskFull
    /\ diskFull' = FALSE
    /\ UNCHANGED <<slotA, slotB, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, ballast, enospcFailed, crashes, lastCommitted, startFailed, resetFailed>>

\* The ballast is given up (release_ballast: an ENOSPC elsewhere spent it).
ReleaseBallast ==
    /\ ballast
    /\ ballast' = FALSE
    /\ UNCHANGED <<slotA, slotB, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, diskFull, enospcFailed, crashes, lastCommitted, startFailed, resetFailed>>

\* A start (init_survival_storage): the ballast is grown back only with room to spare; on a full disk the start goes
\* on without it. Mode "regrowfull", the old code, tried anyway, and the start failed.
Start ==
    /\ lockHolder = None /\ \A p \in Procs : pc[p] = "idle"
    /\ ~ballast
    /\ IF diskFull
         THEN /\ startFailed' = (Mode = "regrowfull")
              /\ UNCHANGED ballast
         ELSE /\ ballast' = TRUE
              /\ UNCHANGED startFailed
    /\ UNCHANGED <<slotA, slotB, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, diskFull, enospcFailed, crashes, lastCommitted, resetFailed>>

\* A newer core writes the record with an additive minor: a whole frame, the next generation, in the target slot.
ExternalUpgradeMinor ==
    /\ lockHolder = None /\ \A p \in Procs : pc[p] = "idle"
    /\ disk.state = "ok" /\ disk.minor < MaxMinor
    /\ WriteSlot([kind |-> "valid", gen |-> MaxValidGen + 1, rec |-> [disk EXCEPT !.minor = disk.minor + 1]])
    /\ lastCommitted' = [disk EXCEPT !.minor = disk.minor + 1]
    /\ UNCHANGED <<lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, rejectedCompat, diskFull, ballast, enospcFailed, crashes, startFailed, resetFailed>>

RejectCompat ==
    /\ Mode = "badcompat" /\ disk.state = "ok" /\ disk.minor > 0 /\ ~rejectedCompat
    /\ rejectedCompat' = TRUE
    /\ UNCHANGED <<slotA, slotB, lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   everUnreadable, diskFull, ballast, enospcFailed, crashes, lastCommitted, startFailed, resetFailed>>

\* Both slots go bad from outside (the disk rots, or a newer major core wrote both): unreadable.
ExternalCorrupt ==
    /\ lockHolder = None /\ \A p \in Procs : pc[p] = "idle"
    /\ disk.state = "ok" /\ crashes < MaxCrashes
    /\ slotA' = TornSlot /\ slotB' = TornSlot
    /\ everUnreadable' = TRUE
    /\ crashes' = crashes + 1
    /\ UNCHANGED <<lockHolder, pc, staged, opTag, opArg, committedShun, committedHeld,
                   rejectedCompat, diskFull, ballast, enospcFailed, lastCommitted, startFailed, resetFailed>>

\* `core reset-record`: a person moves an unreadable record aside (its bytes kept) and the root starts with none.
ResetRecord ==
    /\ lockHolder = None /\ \A p \in Procs : pc[p] = "idle"
    /\ disk.state = "corrupt"
    /\ IF Mode = "resetfull" /\ diskFull /\ ~ballast
         THEN /\ resetFailed' = TRUE
              /\ UNCHANGED <<slotA, slotB, everUnreadable, lastCommitted, committedShun, committedHeld, ballast>>
         ELSE /\ slotA' = EmptySlot /\ slotB' = EmptySlot
              /\ everUnreadable' = FALSE
              /\ lastCommitted' = EmptyRec
              /\ committedShun' = {} /\ committedHeld' = {}
              /\ ballast' = IF diskFull /\ ballast THEN FALSE ELSE ballast
              /\ UNCHANGED resetFailed
    /\ UNCHANGED <<lockHolder, pc, staged, opTag, opArg, rejectedCompat, diskFull, enospcFailed, crashes,
                   startFailed>>

Init ==
    /\ slotA = EmptySlot /\ slotB = EmptySlot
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
    /\ lastCommitted = EmptyRec
    /\ startFailed = FALSE
    /\ resetFailed = FALSE

Next ==
    \/ \E p \in Procs :
        \/ \E b \in Builds : AcquireSetLastGood(p, b) \/ AcquireBeginProb(p, b) \/ AcquireShun(p, b) \/ AcquireUnshun(p, b)
        \/ \E h \in HeldIds : AcquireUpsertHeld(p, h) \/ AcquireRemoveHeld(p, h)
        \/ \E x \in Handovers : AcquireSetHandover(p, x)
        \/ AcquireCommitProb(p) \/ AcquireRollbackProb(p) \/ AcquireStepBackRing(p) \/ AcquireTakeHandover(p)
        \/ WriteCommit(p) \/ WriteCrash(p)
    \/ ExternalDiskFill \/ ExternalDiskRefill \/ ExternalDiskFreed \/ ReleaseBallast \/ Start
    \/ ExternalUpgradeMinor
    \/ RejectCompat
    \/ ExternalCorrupt \/ ResetRecord

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------

TypeOK ==
    /\ slotA.kind \in {"empty", "valid", "corrupt"} /\ slotB.kind \in {"empty", "valid", "corrupt"}
    /\ slotA.gen \in Nat /\ slotB.gen \in Nat
    /\ disk.state \in {"missing", "ok", "corrupt"}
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

\* The generations stay small enough to check (a state constraint): the writes, not the counter, are what matter.
GenBound == slotA.gen <= MaxGen /\ slotB.gen <= MaxGen

Mutex == Cardinality({p \in Procs : pc[p] = "writing"}) <= 1
\* What a load returns is the last finished write, whatever was torn after it (with nothing unreadable from outside).
AtomicDurable == (~everUnreadable /\ disk.state # "corrupt") => disk = lastCommitted
\* A torn write never leaves the record unreadable: with one crash, a load finds the record or no record yet.
FirstTearReadable == (~everUnreadable /\ crashes <= 1) => disk.state \in {"missing", "ok"}
\* A start on a full disk goes on.
StartSurvivesFullDisk == ~startFailed
\* H1: reset_storage recovers an unreadable record even on a full disk with no ballast.
ResetRecoversFullDisk == ~resetFailed
NoClobberUnreadable == everUnreadable => disk.state = "corrupt"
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
