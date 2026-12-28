------------------------------- MODULE V1Gate -------------------------------
(* The importer's gate (app/migration/importer_gate.h, roadmap row 5.3).

   What the import held back from v2's live records while v1 might still be running (v1's wakes and timers, what its
   driver owed each session, the mail it held) is released into v2 only once v1 is confirmed stopped: the gate takes
   v1's own store lock (an exclusive flock on <v1>/store, which v1.0.80's server holds while it runs), without waiting,
   and holds it for the whole release, which is one transaction on the v2 store. A v2 engine with the v2 store open
   holds that store's lock, so the gate is refused then too, after taking v1's lock, and lets v1's lock go.

   A v1 that ran on after the import may have done itself what the import holds back (moved: its store or notes are no
   longer what the import read). The gate checks that under v1's lock and is refused; a new import starts over.

   An import made while v1 ran carries no secret, no sign-in and nothing else that moves only at the switch (whole is
   FALSE: the importer did not hold v1's lock). The gate refuses it whatever v1 did since; a new import starts over.

   v1 starts again only while nothing of its is live in v2: after a release v1 is retired (starting it again is a
   rollback, the cutover's business, row 5.5); a new import (Import) holds everything back again.

   Bug selects a deliberately broken variant; each must be refused by the invariant its witness names:
     no_lock        the gate releases without v1's lock (v1 still running)         -> NoBothRun
     unlock_first   the gate lets v1's lock go before its transaction               -> ReleaseUnderLock
     stale          the gate releases an import v1 has moved on from                -> NoStaleRelease
     part           the gate releases an import made while v1 ran                   -> NoPartRelease *)
EXTENDS FiniteSets, Naturals

CONSTANTS Items, MaxStarts, Bug

Bugs == {"none", "no_lock", "unlock_first", "stale", "part"}
Locks == {"free", "v1", "gate"}
Phases == {"idle", "locked", "committed"}

VARIABLES
    v1,               \* "running" or "stopped"
    lock,             \* who holds v1's store lock
    phase,            \* the gate's: idle, locked (v1's lock held, v2 store not yet open), committed
    gated,            \* held back: in import.v1_wake, import.v1_pending, import.v1_mail
    live,             \* released into v2's live records: bus.wake, the driver's queue, bus.msg
    engineOpen,       \* a v2 engine has the v2 store open (and so its lock)
    moved,            \* v1 wrote its store or notes after the import now in --to read them
    whole,            \* the import now in --to was made with v1's lock held: everything of v1 is in it
    starts,           \* times v1 started (a bound for the model)
    committedLocked   \* history: every release committed while the gate held v1's lock

vars == <<v1, lock, phase, gated, live, engineOpen, moved, whole, starts, committedLocked>>

TypeOK ==
    /\ Bug \in Bugs
    /\ v1 \in {"running", "stopped"}
    /\ lock \in Locks
    /\ phase \in Phases
    /\ gated \subseteq Items /\ live \subseteq Items
    /\ engineOpen \in BOOLEAN
    /\ moved \in BOOLEAN
    /\ whole \in BOOLEAN
    /\ starts \in 0..MaxStarts
    /\ committedLocked \in BOOLEAN

\* Just after an import: everything held back; v1 running (it holds its lock) or stopped.
Init ==
    /\ v1 \in {"running", "stopped"}
    /\ lock = IF v1 = "running" THEN "v1" ELSE "free"
    /\ phase = "idle"
    /\ gated = Items
    /\ live = {}
    /\ engineOpen = FALSE
    /\ moved = FALSE
    /\ whole = (v1 = "stopped")
    /\ starts = 0
    /\ committedLocked = TRUE

\* v1 starts: its store's open takes the lock, and fails while anyone else holds it.
V1Start ==
    /\ v1 = "stopped"
    /\ lock = "free"
    /\ live = {}
    /\ starts < MaxStarts
    /\ v1' = "running"
    /\ lock' = "v1"
    /\ starts' = starts + 1
    /\ UNCHANGED <<phase, gated, live, engineOpen, moved, whole, committedLocked>>

V1Stop ==
    /\ v1 = "running"
    /\ lock = "v1"
    /\ v1' = "stopped"
    /\ lock' = "free"
    /\ UNCHANGED <<phase, gated, live, engineOpen, moved, whole, starts, committedLocked>>

\* v1, running, writes its store or notes: it may have done what the import holds back.
V1Work ==
    /\ v1 = "running"
    /\ moved' = TRUE
    /\ UNCHANGED <<v1, lock, phase, gated, live, engineOpen, whole, starts, committedLocked>>

\* An engine opens the v2 store (never while the gate has it open).
EngineOpen ==
    /\ ~engineOpen
    /\ phase = "idle"
    /\ engineOpen' = TRUE
    /\ UNCHANGED <<v1, lock, phase, gated, live, moved, whole, starts, committedLocked>>

EngineClose ==
    /\ engineOpen
    /\ engineOpen' = FALSE
    /\ UNCHANGED <<v1, lock, phase, gated, live, moved, whole, starts, committedLocked>>

\* The gate takes v1's lock, without waiting.
GateLock ==
    /\ phase = "idle"
    /\ lock = "free" \/ Bug = "no_lock"
    /\ phase' = "locked"
    /\ lock' = IF lock = "free" THEN "gate" ELSE lock
    /\ UNCHANGED <<v1, gated, live, engineOpen, moved, whole, starts, committedLocked>>

\* Refused, nothing changed: v1's lock is held (v1 still running) ...
GateRefusedV1 ==
    /\ phase = "idle"
    /\ lock # "free"
    /\ Bug # "no_lock"
    /\ UNCHANGED vars

\* ... or the v2 store is held by an engine: v1's lock goes.
GateRefusedV2 ==
    /\ phase = "locked"
    /\ engineOpen
    /\ phase' = "idle"
    /\ lock' = IF lock = "gate" THEN "free" ELSE lock
    /\ UNCHANGED <<v1, gated, live, engineOpen, moved, whole, starts, committedLocked>>

\* ... or v1 wrote its store or notes since the import: v1's lock goes.
GateRefusedStale ==
    /\ phase = "locked"
    /\ moved
    /\ Bug # "stale"
    /\ phase' = "idle"
    /\ lock' = IF lock = "gate" THEN "free" ELSE lock
    /\ UNCHANGED <<v1, gated, live, engineOpen, moved, whole, starts, committedLocked>>

\* ... or the import was made while v1 ran: v1's lock goes.
GateRefusedPart ==
    /\ phase = "locked"
    /\ ~whole
    /\ Bug # "part"
    /\ phase' = "idle"
    /\ lock' = IF lock = "gate" THEN "free" ELSE lock
    /\ UNCHANGED <<v1, gated, live, engineOpen, moved, whole, starts, committedLocked>>

\* Bug unlock_first: v1's lock is let go before the transaction.
EarlyUnlock ==
    /\ Bug = "unlock_first"
    /\ phase = "locked"
    /\ lock = "gate"
    /\ lock' = "free"
    /\ UNCHANGED <<v1, phase, gated, live, engineOpen, moved, whole, starts, committedLocked>>

\* The release: one transaction moves everything held back into v2's live records.
GateCommit ==
    /\ phase = "locked"
    /\ ~engineOpen
    /\ whole \/ Bug = "part"
    /\ ~moved \/ Bug = "stale"
    /\ live' = live \cup gated
    /\ gated' = {}
    /\ phase' = "committed"
    /\ committedLocked' = (committedLocked /\ lock = "gate")
    /\ UNCHANGED <<v1, lock, engineOpen, moved, whole, starts>>

\* The gate closes the v2 store and lets v1's lock go.
GateDone ==
    /\ phase = "committed"
    /\ phase' = "idle"
    /\ lock' = IF lock = "gate" THEN "free" ELSE lock
    /\ UNCHANGED <<v1, gated, live, engineOpen, moved, whole, starts, committedLocked>>

\* A new import into a fresh v2 state directory: everything held back again.
Import ==
    /\ phase = "idle"
    /\ ~engineOpen
    /\ gated' = Items
    /\ live' = {}
    /\ moved' = FALSE
    /\ whole' = (lock = "free")
    /\ UNCHANGED <<v1, lock, phase, engineOpen, starts, committedLocked>>

Next ==
    \/ V1Start \/ V1Stop \/ V1Work \/ EngineOpen \/ EngineClose
    \/ GateLock \/ GateRefusedV1 \/ GateRefusedV2 \/ GateRefusedStale \/ GateRefusedPart \/ EarlyUnlock \/ GateCommit \/ GateDone
    \/ Import

Spec == Init /\ [][Next]_vars

\* ---- What must hold ----

\* Nothing held back is live in v2 while v1 runs: no wake, prompt or held mail is given by both servers.
NoBothRun == v1 = "running" => live = {}

\* A release happens only under v1's lock, held by the gate.
ReleaseUnderLock == committedLocked

\* Nothing is live in v2 that v1 may have done itself after the import.
NoStaleRelease == live # {} => ~moved

\* Nothing is live in v2 from an import that left something of v1 behind.
NoPartRelease == live # {} => whole

\* Nothing is lost or given twice: each item is held back or live, never both.
NothingLost == gated \cap live = {} /\ gated \cup live = Items

\* v1 runs exactly when it holds its lock.
V1HoldsItsLock == (v1 = "running") <=> (lock = "v1")
=============================================================================
