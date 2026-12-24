------------------------------ MODULE V1Import ------------------------------
(* The side-by-side importer's state machine (app/migration/importer.h, roadmap row 5.1).

   One v2 state directory (--to), runs of the importer into it, an engine that may open it, and the person who may
   clear it. A run reads v1 (and may refuse there, writing nothing), places the in-progress marker FIRST, writes each
   kind, writes the receipt, and removes the marker LAST. A run may be cut off at any point (Crash) and leaves the disk
   as it was at that moment. The engine opens a directory only without the marker.

   The directory's state is what import_state_of() reads off the disk: the marker means in_progress, else the receipt
   means complete, else anything in it means foreign, else empty.

   v1 may still be running (row 5.2): it changes its own files at any moment (V1Write). A change to a file this read
   of v1 has already read makes the read stale. A run takes its snapshot by reading every kind and then checking that
   nothing it read has changed (V1Source::verify): unchanged, the snapshot is taken ("verified"); changed, it reads
   again (Reread), at most MaxAttempts times, then refuses with nothing written. Only a verified run writes.

   One run at a time (Begin needs no run active): of runs that race into one empty --to, the code lets one start, by
   creating the marker O_EXCL.

   Bug selects a deliberately broken variant; each must be refused by the invariant its witness names:
     open_incomplete    the engine opens a directory that holds the marker            -> NoOpenIncomplete
     marker_late        the marker is placed after the first kind is written          -> NoOpenPartial
     rerun_overwrites   a run starts over a directory that is not empty               -> CompleteStays
     write_v1           a run changes a v1 file                                       -> V1Untouched
     no_verify          a run takes its snapshot without checking what it read        -> NoStaleImport *)
EXTENDS FiniteSets, Naturals

CONSTANTS Kinds, MaxRuns, MaxAttempts, Bug

Bugs == {"none", "open_incomplete", "marker_late", "rerun_overwrites", "write_v1", "no_verify"}
Runs == {"idle", "reading", "verified", "writing", "sealed", "done", "refused", "failed"}
Dirs == {"empty", "in_progress", "complete", "foreign"}

VARIABLES
    run,            \* the current (or last) run's phase
    written,        \* the kinds whose data is in --to
    marker,         \* the in-progress marker is in --to
    receipt,        \* the receipt is in --to
    other,          \* --to holds files no import made (an engine's own state)
    engineOpen,     \* an engine has --to open
    v1Changed,      \* a v1 file differs from before
    completedOnce,  \* --to has been complete since it was last cleared (history)
    runs,           \* runs begun
    stale,          \* v1 changed a file this read of it has read
    attempt,        \* the read of v1 this run is on (1 = the first)
    heldStale       \* the run's snapshot holds a stale read (history: set when it is taken)

vars == <<run, written, marker, receipt, other, engineOpen, v1Changed, completedOnce, runs, stale, attempt, heldStale>>
snap == <<stale, attempt, heldStale>>

DirState ==
    IF marker THEN "in_progress"
    ELSE IF receipt THEN "complete"
    ELSE IF written # {} \/ other THEN "foreign"
    ELSE "empty"

Active == run \in {"reading", "verified", "writing", "sealed"}

TypeOK ==
    /\ Bug \in Bugs
    /\ run \in Runs
    /\ written \subseteq Kinds
    /\ marker \in BOOLEAN /\ receipt \in BOOLEAN /\ other \in BOOLEAN
    /\ engineOpen \in BOOLEAN /\ v1Changed \in BOOLEAN /\ completedOnce \in BOOLEAN
    /\ runs \in 0..MaxRuns
    /\ stale \in BOOLEAN /\ heldStale \in BOOLEAN
    /\ attempt \in 0..MaxAttempts
    /\ DirState \in Dirs

Init ==
    /\ run = "idle"
    /\ written = {}
    /\ marker = FALSE
    /\ receipt = FALSE
    /\ other = FALSE
    /\ engineOpen = FALSE
    /\ v1Changed = FALSE
    /\ completedOnce = FALSE
    /\ runs = 0
    /\ stale = FALSE
    /\ attempt = 0
    /\ heldStale = FALSE

\* A run begins: it opens v1 and reads every kind.
Begin ==
    /\ ~Active
    /\ runs < MaxRuns
    /\ run' = "reading"
    /\ runs' = runs + 1
    /\ stale' = FALSE
    /\ attempt' = 1
    /\ heldStale' = FALSE
    /\ UNCHANGED <<written, marker, receipt, other, engineOpen, v1Changed, completedOnce>>

\* One kind's read() is done (a step the trace records; the model reads no data).
ReadKind ==
    /\ run = "reading"
    /\ UNCHANGED vars

\* v1, still running, changes one of its files. `hit`: a file this read of v1 has already read.
V1Write(hit) ==
    /\ stale' = (stale \/ (run = "reading" /\ hit))
    /\ UNCHANGED <<run, written, marker, receipt, other, engineOpen, v1Changed, completedOnce, runs, attempt, heldStale>>

\* The check finds a change: every kind reads again, from a fresh look at v1.
Reread ==
    /\ run = "reading"
    /\ stale
    /\ attempt < MaxAttempts
    /\ stale' = FALSE
    /\ attempt' = attempt + 1
    /\ UNCHANGED <<run, written, marker, receipt, other, engineOpen, v1Changed, completedOnce, runs, heldStale>>

\* The check finds nothing changed: the snapshot is taken. (Bug no_verify: taken without the check.)
Verified ==
    /\ run = "reading"
    /\ ~stale \/ Bug = "no_verify"
    /\ run' = "verified"
    /\ heldStale' = stale
    /\ UNCHANGED <<written, marker, receipt, other, engineOpen, v1Changed, completedOnce, runs, stale, attempt>>

\* Refused before anything is written: bad v1 data or a v1 that changed under the last read (reading), or --to not
\* empty or the two overlapping (verified).
Refuse ==
    /\ run \in {"reading", "verified"}
    /\ run' = "refused"
    /\ UNCHANGED <<written, marker, receipt, other, engineOpen, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

\* --to is empty: the marker is placed, first.
Start ==
    /\ run = "verified"
    /\ DirState = "empty" \/ Bug = "rerun_overwrites"
    /\ run' = "writing"
    /\ marker' = (Bug # "marker_late")
    /\ receipt' = FALSE
    /\ written' = {}
    /\ UNCHANGED <<other, engineOpen, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

WriteKind(k) ==
    /\ run = "writing"
    /\ k \in Kinds \ written
    /\ written' = written \cup {k}
    /\ UNCHANGED <<run, marker, receipt, other, engineOpen, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

\* Bug marker_late: the marker comes only after a kind is already in --to.
LateMarker ==
    /\ Bug = "marker_late"
    /\ run = "writing"
    /\ ~marker
    /\ written # {}
    /\ marker' = TRUE
    /\ UNCHANGED <<run, written, receipt, other, engineOpen, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

\* Bug write_v1: a run writes to v1.
WriteV1 ==
    /\ Bug = "write_v1"
    /\ run = "writing"
    /\ v1Changed' = TRUE
    /\ UNCHANGED <<run, written, marker, receipt, other, engineOpen, completedOnce, runs>>
    /\ UNCHANGED snap

\* Every kind is written: the receipt.
Seal ==
    /\ run = "writing"
    /\ written = Kinds
    /\ marker
    /\ receipt' = TRUE
    /\ run' = "sealed"
    /\ UNCHANGED <<written, marker, other, engineOpen, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

\* The marker goes, last: complete.
Unmark ==
    /\ run = "sealed"
    /\ marker' = FALSE
    /\ run' = "done"
    /\ completedOnce' = TRUE
    /\ UNCHANGED <<written, receipt, other, engineOpen, v1Changed, runs>>
    /\ UNCHANGED snap

\* The run is cut off: the disk stays as it is.
Crash ==
    /\ Active
    /\ run' = "failed"
    /\ UNCHANGED <<written, marker, receipt, other, engineOpen, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

\* The engine opens --to (and makes its own state there). Its gate refuses the marker.
EngineOpen ==
    /\ ~engineOpen
    /\ ~marker \/ Bug = "open_incomplete"
    /\ engineOpen' = TRUE
    /\ other' = TRUE
    /\ UNCHANGED <<run, written, marker, receipt, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

\* The engine's gate refuses (a step the trace records; nothing changes).
EngineRefused ==
    /\ ~engineOpen
    /\ marker
    /\ UNCHANGED vars

EngineClose ==
    /\ engineOpen
    /\ engineOpen' = FALSE
    /\ UNCHANGED <<run, written, marker, receipt, other, v1Changed, completedOnce, runs>>
    /\ UNCHANGED snap

\* The person removes --to.
Clear ==
    /\ ~engineOpen
    /\ ~Active
    /\ written' = {}
    /\ marker' = FALSE
    /\ receipt' = FALSE
    /\ other' = FALSE
    /\ completedOnce' = FALSE
    /\ UNCHANGED <<run, engineOpen, v1Changed, runs>>
    /\ UNCHANGED snap

Next ==
    \/ Begin \/ ReadKind \/ \E hit \in BOOLEAN : V1Write(hit) \/ Reread \/ Verified
    \/ Refuse \/ Start \/ \E k \in Kinds : WriteKind(k) \/ LateMarker \/ WriteV1
    \/ Seal \/ Unmark \/ Crash
    \/ EngineOpen \/ EngineRefused \/ EngineClose \/ Clear

Spec == Init /\ [][Next]_vars

\* ---- What must hold ----

\* v1 is only read.
V1Untouched == ~v1Changed

\* The engine never has a directory open while it holds the marker.
NoOpenIncomplete == engineOpen => ~marker

\* The engine never has a partial import open: what it opens holds no kind, or every kind and the receipt.
NoOpenPartial == engineOpen => (written = {} \/ (receipt /\ written = Kinds))

\* Part of an import on disk without its receipt is always marked.
PartialIsMarked == (written # {} /\ ~receipt) => marker

\* A receipt means every kind is there.
CompleteIsWhole == receipt => written = Kinds

\* A complete import stays complete until the person clears it: no run writes over it.
CompleteStays == completedOnce => (receipt /\ ~marker /\ written = Kinds)

\* A run writes only from a snapshot whose reads v1 had not changed when it was taken.
NoStaleImport == run \in {"verified", "writing", "sealed", "done"} => ~heldStale
=============================================================================
