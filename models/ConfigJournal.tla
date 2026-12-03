---------------------------- MODULE ConfigJournal ----------------------------
(***************************************************************************)
(* The config helper's store (tools/config/local.go): two files, written   *)
(* under the directory's exclusive flock by one writer at a time.          *)
(*                                                                         *)
(*   state.json     the rows, `committed` (the journal's committed length;  *)
(*                  the code counts bytes, the model whole entries) and    *)
(*                  `nextId`; a store from before the journal holds the    *)
(*                  history inline instead (`inline`). It is replaced      *)
(*                  atomically (temp file, fsync, rename, directory        *)
(*                  fsync): its rename is the commit.                      *)
(*   history.jsonl  `journal`: one entry per line, appended only. A crash  *)
(*                  keeps what was fsynced (`durable`) and maybe more of   *)
(*                  what was written after, the last entry maybe torn.     *)
(*                                                                         *)
(* A write: Truncate the journal to the committed length; Append the       *)
(* inline entries (a store before the journal, once) and its own entry;    *)
(* Sync the journal; Commit state.json with the new length, the next id    *)
(* and no inline entries. A Crash may come between any two steps.          *)
(* Readers see the inline entries, then the journal up to `committed`.     *)
(*                                                                         *)
(* An entry is <<id, attempt>>: the attempt is a ghost, the write's own    *)
(* identity, so that a stale entry left by a crashed attempt is told from  *)
(* the one a later attempt writes with the same id. `done` (ghost) is      *)
(* every committed write's entry, in commit order, the legacy ones first.  *)
(*                                                                         *)
(* HistoryExact: the history a reader sees is exactly `done`, in order: no *)
(* committed entry lost, none invented, no torn one. Reversed witnesses    *)
(* (the WCJ modules in witnesses/): state.json committed before the      *)
(* journal holds the entry, a reader that reads past the committed length, and a writer that *)
(* appends without truncating first. ConfigJournalTrace.tla checks the     *)
(* code's walk (tools/config/local_walk_test.go) against Next.             *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS
    Legacies,     \* the numbers of inline entries a store may start with (0: born with the journal)
    MaxAttempts   \* the writes begun, each of which may crash

VARIABLES inline, committed, nextId, journal, durable, pc, attempt, done

vars == <<inline, committed, nextId, journal, durable, pc, attempt, done>>

Torn == <<0, 0>>    \* a line cut short by a crash; no write has id 0

Min(a, b) == IF a < b THEN a ELSE b

\* The history a reader sees: the inline entries, then the journal up to the committed length (the code refuses a
\* journal shorter than that: here, an empty view, which HistoryExact rejects whenever anything was committed).
ViewBy(limit) == IF limit <= Len(journal) THEN inline \o SubSeq(journal, 1, limit) ELSE <<>>
View == ViewBy(committed)

Init ==
    /\ \E n \in Legacies : inline = [i \in 1..n |-> <<i, 0>>]
    /\ committed = 0
    /\ nextId = Len(inline) + 1
    /\ journal = <<>>
    /\ durable = 0
    /\ pc = "idle"
    /\ attempt = 0
    /\ done = inline

\* f.Truncate(s.Journal). The truncate is not synced: a crash may bring back the old tail, which lies past the
\* committed length and is cut again; the model keeps it cut, which a reader cannot tell apart.
TruncateWith(keep) ==
    /\ pc = "idle" /\ attempt < MaxAttempts
    /\ attempt' = attempt + 1
    /\ journal' = SubSeq(journal, 1, keep)
    /\ durable' = Min(durable, keep)
    /\ pc' = "truncated"
    /\ UNCHANGED <<inline, committed, nextId, done>>
Truncate == TruncateWith(committed)

\* f.WriteAt(inline entries, then this write's, s.Journal).
AppendEntry ==
    /\ pc = "truncated"
    /\ journal' = journal \o inline \o << <<nextId, attempt>> >>
    /\ pc' = "appended"
    /\ UNCHANGED <<inline, committed, nextId, durable, attempt, done>>

\* f.Sync(): every byte written is on disk.
Sync ==
    /\ pc = "appended"
    /\ durable' = Len(journal)
    /\ pc' = "synced"
    /\ UNCHANGED <<inline, committed, nextId, journal, attempt, done>>

\* writeState: the new length, the next id, no inline entries; the write is committed.
Commit ==
    /\ pc = "synced"
    /\ committed' = Len(journal)
    /\ inline' = <<>>
    /\ nextId' = nextId + 1
    /\ done' = Append(done, <<nextId, attempt>>)
    /\ pc' = "idle"
    /\ UNCHANGED <<journal, durable, attempt>>

\* The process or the machine stops mid-write. state.json is the last one committed; the journal keeps at least what
\* was synced, maybe more of what was written after it, the last entry kept maybe torn.
Crash ==
    /\ pc # "idle"
    /\ pc' = "idle"
    /\ \E k \in durable..Len(journal), torn \in BOOLEAN :
          /\ torn => k < Len(journal)
          /\ journal' = SubSeq(journal, 1, k) \o (IF torn THEN <<Torn>> ELSE <<>>)
          /\ durable' = Len(journal')
    /\ UNCHANGED <<inline, committed, nextId, attempt, done>>

NextWith(T, C) == T \/ AppendEntry \/ Sync \/ C \/ Crash
Next == NextWith(Truncate, Commit)

Spec == Init /\ [][Next]_vars

Entry == (Nat \X Nat)

TypeOK ==
    /\ inline \in Seq(Entry)
    /\ committed \in Nat /\ nextId \in Nat /\ durable \in Nat
    /\ journal \in Seq(Entry)
    /\ pc \in {"idle", "truncated", "appended", "synced"}
    /\ attempt \in 0..MaxAttempts
    /\ done \in Seq(Entry)

\* Readers take the directory's lock shared, so they read between writes: when no write is under way, which after a
\* crash is at once (the dead writer's lock is gone). Then the history a reader sees is exactly the committed writes,
\* in order.
HistoryExactBy(view) == pc = "idle" => view = done
HistoryExact == HistoryExactBy(View)

\* The committed part of the journal is on disk and whole, and the ids run 1 up with nothing missing.
CommittedDurable == committed <= durable /\ \A i \in 1..committed : journal[i] # Torn
IdsInOrder == \A i \in 1..Len(done) : done[i][1] = i
NextIdFresh == nextId = Len(done) + 1
=============================================================================
