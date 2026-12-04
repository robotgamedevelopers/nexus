------------------------------ MODULE CoreDurable ------------------------------
(***************************************************************************)
(* nexus core's durable_replace (core/platform/platform.h; posix.cpp and    *)
(* win32.cpp, internal.h's Step names the same steps): a layout model of    *)
(* the two directory entries (the target and its temporary, <path>.tmp),    *)
(* the files they name, and what of each is in memory (the OS's cache) and *)
(* what is on disk.                                                        *)
(*                                                                         *)
(* A file's bytes are two blocks; a whole file of version v is <<v, v>>.    *)
(* The writer's steps: open the temporary (truncating a leftover one, or    *)
(* making a new file), write the new version, flush it, close it, rename    *)
(* it over the target, flush the directory, return. The world's: the OS    *)
(* writes back any prefix of a file's bytes, or the directory, at any       *)
(* time and in any order; the process dies at any point (memory stays);     *)
(* the power fails at any point (memory becomes what was on disk). The      *)
(* caller retries a write that did not return.                             *)
(*                                                                         *)
(* Mode "replace" is the code. The reversed witnesses (witnesses/):         *)
(*   "nosync"    the rename before the temporary's bytes are flushed: the   *)
(*               directory reaches the disk first, the power fails, the     *)
(*               target is empty (WholeOnDisk fails)                       *)
(*   "inplace"   the target truncated and written where it is: a reader     *)
(*               sees it empty (WholeInMemory fails)                       *)
(*   "nodirsync" returns before the directory is flushed: the power fails,  *)
(*               the target is the version before the one returned          *)
(*               (DurableOnDisk fails)                                     *)
(***************************************************************************)
EXTENDS Integers, Sequences

CONSTANTS Mode, MaxVersion, MaxCrashes, MaxFiles

ASSUME Mode \in {"replace", "nosync", "inplace", "nodirsync"}

VARIABLES
    dirMem,    \* the directory as the OS shows it: [Names -> file, 0 for none]
    dirDisk,   \* the directory on disk
    dataMem,   \* each file's bytes as the OS shows them
    dataDisk,  \* each file's bytes on disk
    made,      \* how many files have been made
    fd,        \* the file the writer's descriptor is open on, 0 for none
    pc,        \* the writer's next step
    want,      \* the version being written
    durable,   \* the last version durable_replace returned for
    crashes,   \* deaths and power failures so far
    returned   \* durable_replace has just returned

vars == <<dirMem, dirDisk, dataMem, dataDisk, made, fd, pc, want, durable, crashes, returned>>

Names == {"target", "temp"}
Files == 1..MaxFiles
Whole(v) == <<v, v>>
IsWhole(d) == Len(d) = 2 /\ d[1] = d[2]
VersionOf(d) == IF IsWhole(d) THEN d[1] ELSE -1
Prefixes(d) == {SubSeq(d, 1, k) : k \in 0..Len(d)}
\* How many leading blocks two files share.
Common(a, b) == LET n == IF Len(a) < Len(b) THEN Len(a) ELSE Len(b) IN
    CHOOSE k \in 0..n : /\ SubSeq(a, 1, k) = SubSeq(b, 1, k)
                        /\ (k = n \/ a[k + 1] # b[k + 1])

\* The target exists with version 0, on disk too.
Init ==
    /\ dirMem = [n \in Names |-> IF n = "target" THEN 1 ELSE 0]
    /\ dirDisk = dirMem
    /\ dataMem = [f \in Files |-> IF f = 1 THEN Whole(0) ELSE <<>>]
    /\ dataDisk = dataMem
    /\ made = 1
    /\ fd = 0
    /\ pc = "open"
    /\ want = 1
    /\ durable = 0
    /\ crashes = 0
    /\ returned = FALSE

\* open(<path>.tmp, O_CREAT | O_TRUNC): a leftover temporary is truncated, else a new file is made and named.
\* Mode "inplace" opens the target itself, truncating it.
Open ==
    /\ pc = "open" /\ want <= MaxVersion
    /\ IF Mode = "inplace"
         THEN /\ fd' = dirMem["target"]
              /\ dataMem' = [dataMem EXCEPT ![dirMem["target"]] = <<>>]
              /\ UNCHANGED <<dirMem, made>>
         ELSE IF dirMem["temp"] # 0
           THEN /\ fd' = dirMem["temp"]
                /\ dataMem' = [dataMem EXCEPT ![dirMem["temp"]] = <<>>]
                /\ UNCHANGED <<dirMem, made>>
           ELSE /\ made < MaxFiles
                /\ made' = made + 1
                /\ fd' = made + 1
                /\ dirMem' = [dirMem EXCEPT !["temp"] = made + 1]
                /\ UNCHANGED dataMem
    /\ pc' = "write"
    /\ returned' = FALSE
    /\ UNCHANGED <<dirDisk, dataDisk, want, durable, crashes>>

Write ==
    /\ pc = "write"
    /\ dataMem' = [dataMem EXCEPT ![fd] = Whole(want)]
    /\ pc' = IF Mode = "nosync" THEN "close" ELSE IF Mode = "inplace" THEN "syncdir" ELSE "sync"
    /\ UNCHANGED <<dirMem, dirDisk, dataDisk, made, fd, want, durable, crashes, returned>>

\* fsync (F_FULLFSYNC on Apple, FlushFileBuffers on Windows): the file's bytes are on disk.
Sync ==
    /\ pc = "sync"
    /\ dataDisk' = [dataDisk EXCEPT ![fd] = dataMem[fd]]
    /\ pc' = "close"
    /\ UNCHANGED <<dirMem, dirDisk, dataMem, made, fd, want, durable, crashes, returned>>

Close ==
    /\ pc = "close"
    /\ fd' = 0
    /\ pc' = "rename"
    /\ UNCHANGED <<dirMem, dirDisk, dataMem, dataDisk, made, want, durable, crashes, returned>>

\* rename(<path>.tmp, <path>): one step in the directory; the target's old file is no longer named.
Rename ==
    /\ pc = "rename"
    /\ dirMem' = [dirMem EXCEPT !["target"] = dirMem["temp"], !["temp"] = 0]
    /\ pc' = "syncdir"
    /\ UNCHANGED <<dirDisk, dataMem, dataDisk, made, fd, want, durable, crashes, returned>>

\* fsync of the directory (on Windows the rename is written through): the directory is on disk, and durable_replace
\* returns. Mode "nodirsync" returns without it.
SyncDir ==
    /\ pc = "syncdir"
    /\ dirDisk' = IF Mode = "nodirsync" THEN dirDisk ELSE dirMem
    /\ durable' = want
    /\ want' = want + 1
    /\ fd' = 0
    /\ pc' = "open"
    /\ returned' = TRUE
    /\ UNCHANGED <<dirMem, dataMem, dataDisk, made, crashes>>

\* The OS writes back what changed in a file, in part (a prefix of it) or whole, or the whole directory, whenever it
\* likes.
FlushData == \E f \in Files : \E d \in Prefixes(dataMem[f]) :
    /\ d # dataDisk[f]
    /\ Len(d) >= Common(dataMem[f], dataDisk[f])
    /\ dataDisk' = [dataDisk EXCEPT ![f] = d]
    /\ UNCHANGED <<dirMem, dirDisk, dataMem, made, fd, pc, want, durable, crashes, returned>>

FlushDir ==
    /\ dirDisk # dirMem
    /\ dirDisk' = dirMem
    /\ UNCHANGED <<dirMem, dataMem, dataDisk, made, fd, pc, want, durable, crashes, returned>>

\* The process dies: its descriptor closes; memory and disk stay. The caller starts the write again.
Die ==
    /\ crashes < MaxCrashes /\ pc # "open"
    /\ crashes' = crashes + 1
    /\ fd' = 0
    /\ pc' = "open"
    /\ returned' = FALSE
    /\ UNCHANGED <<dirMem, dirDisk, dataMem, dataDisk, made, want, durable>>

\* The power fails: memory is what was on disk.
PowerLoss ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ dirMem' = dirDisk
    /\ dataMem' = dataDisk
    /\ fd' = 0
    /\ pc' = "open"
    /\ returned' = FALSE
    /\ UNCHANGED <<dirDisk, dataDisk, made, want, durable>>

Next == Open \/ Write \/ Sync \/ Close \/ Rename \/ SyncDir \/ FlushData \/ FlushDir \/ Die \/ PowerLoss

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ dirMem \in [Names -> 0..MaxFiles] /\ dirDisk \in [Names -> 0..MaxFiles]
    /\ fd \in 0..MaxFiles /\ made \in 1..MaxFiles
    /\ pc \in {"open", "write", "sync", "close", "rename", "syncdir"}

\* A reader always finds the target whole: some version, never a mix or nothing.
WholeInMemory == dirMem["target"] # 0 /\ IsWhole(dataMem[dirMem["target"]])

\* What a power failure would leave: the target whole.
WholeOnDisk == dirDisk["target"] # 0 /\ IsWhole(dataDisk[dirDisk["target"]])

\* What a power failure would leave is never older than the last version returned.
DurableOnDisk == VersionOf(dataDisk[dirDisk["target"]]) >= durable

\* A return leaves no temporary behind (the layout: at most the target and one temporary, and after a return only
\* the target).
NoTempAfterReturn == returned => dirMem["temp"] = 0
=============================================================================
