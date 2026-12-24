------------------------------ MODULE BoardFiles ------------------------------
\* The files a board note carries (app/broker/board_files.h, board_tools.cpp begin_board, board_bus_host.cpp): kept in
\* a directory a note beside the store, staged whole before the note's one commit names them, dropped once a taker has
\* them all, and settled at every start (files of an import moved out of the store, directories no note names swept).
\* A cut (Cut, or one of the *Cut steps, at the point inside a worker's step it names) ends the server anywhere.
\*
\* Fault (reversed witnesses, each refused):
\*   "commit_first"  the note is committed before its files are whole
\*   "drop_first"    a taken note's files are dropped before they are copied
\*   "erase_first"   an imported file leaves the store before it is whole on disk
\*   "no_sweep"      a start leaves the directories no note names
\*   "no_purge"      a note's record goes and its directory stays
EXTENDS Naturals, FiniteSets

CONSTANTS Notes, Imported, Fault
ASSUME Imported \subseteq Notes

VARIABLES
    up,      \* "down", "starting" (BusBoardHost::open_files) or "up"
    note,    \* note[n]: "none" (not posted yet), "open", "taken", or "gone" (its record was dropped)
    disk,    \* disk[n]: the note's directory: "none", "partial" or "whole"
    rec,     \* rec[n]: the store still holds an imported note's file
    job,     \* job[n]: "idle", "staged" (a post's, before its finish) or "copying" (a take's or a save's)
    got      \* got[n]: the taker has every file
vars == <<up, note, disk, rec, job, got>>

TypeOK ==
    /\ up \in {"down", "starting", "up"}
    /\ note \in [Notes -> {"none", "open", "taken", "gone"}]
    /\ disk \in [Notes -> {"none", "partial", "whole"}]
    /\ rec \in [Notes -> BOOLEAN] /\ got \in [Notes -> BOOLEAN]
    /\ job \in [Notes -> {"idle", "staged", "copying"}]

Init ==
    /\ up = "starting"
    /\ note = [n \in Notes |-> IF n \in Imported THEN "open" ELSE "none"]
    /\ disk = [n \in Notes |-> "none"]
    /\ rec = [n \in Notes |-> n \in Imported]
    /\ job = [n \in Notes |-> "idle"]
    /\ got = [n \in Notes |-> FALSE]

Idle == [n \in Notes |-> "idle"]
Ended == up' = "down" /\ job' = Idle

\* A cut between two steps: what the workers and the loop held is gone.
Cut == up # "down" /\ Ended /\ UNCHANGED <<note, disk, rec, got>>

Restart == up = "down" /\ up' = "starting" /\ UNCHANGED <<note, disk, rec, job, got>>

\* open_files, one record: put, whole and synced, then the erase.
MovePut(n) ==
    /\ up = "starting" /\ rec[n] /\ disk[n] # "whole"
    /\ disk' = [disk EXCEPT ![n] = "whole"]
    /\ rec' = IF Fault = "erase_first" THEN [rec EXCEPT ![n] = FALSE] ELSE rec
    /\ UNCHANGED <<up, note, job, got>>
MovePutCut(n) ==
    /\ up = "starting" /\ rec[n] /\ disk[n] # "whole"
    /\ disk' = [disk EXCEPT ![n] = "partial"]
    /\ rec' = IF Fault = "erase_first" THEN [rec EXCEPT ![n] = FALSE] ELSE rec
    /\ Ended /\ UNCHANGED <<note, got>>
MoveErase(n) ==
    /\ up = "starting" /\ rec[n] /\ disk[n] = "whole"
    /\ rec' = [rec EXCEPT ![n] = FALSE]
    /\ UNCHANGED <<up, note, disk, job, got>>
Started ==
    /\ up = "starting" /\ \A n \in Notes : ~rec[n]
    /\ up' = "up"
    /\ disk' = IF Fault = "no_sweep" THEN disk
               ELSE [n \in Notes |-> IF note[n] \in {"none", "gone"} THEN "none" ELSE disk[n]]
    /\ UNCHANGED <<note, rec, job, got>>

\* board post: the worker stages the files, whole and synced; then the finish commits the note.
Stage(n) ==
    /\ up = "up" /\ note[n] = "none" /\ job[n] = "idle"
    /\ job' = [job EXCEPT ![n] = "staged"]
    /\ disk' = [disk EXCEPT ![n] = IF Fault = "commit_first" THEN "partial" ELSE "whole"]
    /\ note' = IF Fault = "commit_first" THEN [note EXCEPT ![n] = "open"] ELSE note
    /\ UNCHANGED <<up, rec, got>>
StageCut(n) ==
    /\ up = "up" /\ note[n] = "none" /\ job[n] = "idle"
    /\ disk' = [disk EXCEPT ![n] = "partial"]
    /\ Ended /\ UNCHANGED <<note, rec, got>>
Posted(n) ==
    /\ up = "up" /\ job[n] = "staged"
    /\ job' = [job EXCEPT ![n] = "idle"] /\ note' = [note EXCEPT ![n] = "open"]
    /\ disk' = [disk EXCEPT ![n] = "whole"]
    /\ UNCHANGED <<up, rec, got>>
\* The commit was refused, or the call was dropped before its finish: the stage goes.
Refused(n) ==
    /\ up = "up" /\ job[n] = "staged"
    /\ job' = [job EXCEPT ![n] = "idle"] /\ disk' = [disk EXCEPT ![n] = "none"]
    /\ UNCHANGED <<up, note, rec, got>>
\* The store could not confirm the commit: durable or not, the files stay, and the server fails stop.
Uncertain(n, durable) ==
    /\ up = "up" /\ job[n] = "staged"
    /\ note' = IF durable THEN [note EXCEPT ![n] = "open"] ELSE note
    /\ Ended /\ UNCHANGED <<disk, rec, got>>

\* board take: the one commit, on the loop.
Take(n) ==
    /\ up = "up" /\ note[n] = "open" /\ job[n] = "idle"
    /\ note' = [note EXCEPT ![n] = "taken"]
    /\ job' = [job EXCEPT ![n] = "copying"]
    /\ disk' = IF Fault = "drop_first" THEN [disk EXCEPT ![n] = "none"] ELSE disk
    /\ UNCHANGED <<up, rec, got>>
\* board save, by the taker, after a copy that did not finish.
Save(n) ==
    /\ up = "up" /\ note[n] = "taken" /\ job[n] = "idle" /\ disk[n] = "whole"
    /\ job' = [job EXCEPT ![n] = "copying"]
    /\ UNCHANGED <<up, note, disk, rec, got>>
\* The worker: the copies, then this note's directory.
Copied(n) ==
    /\ up = "up" /\ job[n] = "copying" /\ disk[n] = "whole"
    /\ disk' = [disk EXCEPT ![n] = "none"]
    /\ got' = [got EXCEPT ![n] = TRUE] /\ job' = [job EXCEPT ![n] = "idle"]
    /\ UNCHANGED <<up, note, rec>>
CopiedCut(n) ==     \* cut after the copies, before the directory is dropped
    /\ up = "up" /\ job[n] = "copying" /\ disk[n] = "whole"
    /\ got' = [got EXCEPT ![n] = TRUE]
    /\ Ended /\ UNCHANGED <<note, disk, rec>>
CopyFailed(n) ==
    /\ up = "up" /\ job[n] = "copying"
    /\ job' = [job EXCEPT ![n] = "idle"]
    /\ UNCHANGED <<up, note, disk, rec, got>>

\* The bus's tick drops the records of notes taken 30 days ago (any of the taken ones), and then drop_outdated their
\* directories, on the loop.
Gone(S) == note' = [n \in Notes |-> IF n \in S THEN "gone" ELSE note[n]]
Taken == {n \in Notes : note[n] = "taken"}
Purge(S) ==
    /\ up = "up" /\ S # {} /\ S \subseteq Taken /\ Gone(S)
    /\ disk' = IF Fault = "no_purge" THEN disk ELSE [n \in Notes |-> IF n \in S THEN "none" ELSE disk[n]]
    /\ UNCHANGED <<up, rec, job, got>>
PurgeCut(S) ==
    /\ up = "up" /\ S # {} /\ S \subseteq Taken /\ Gone(S)
    /\ Ended /\ UNCHANGED <<disk, rec, got>>

Next ==
    \/ Cut \/ Restart \/ Started
    \/ \E S \in SUBSET Notes : Purge(S) \/ PurgeCut(S)
    \/ \E n \in Notes :
        \/ MovePut(n) \/ MovePutCut(n) \/ MoveErase(n)
        \/ Stage(n) \/ StageCut(n) \/ Posted(n) \/ Refused(n) \/ Uncertain(n, TRUE) \/ Uncertain(n, FALSE)
        \/ Take(n) \/ Save(n) \/ Copied(n) \/ CopiedCut(n) \/ CopyFailed(n)
Spec == Init /\ [][Next]_vars

\* No file is lost: a note on the board has its files whole, on disk or still in the store, whatever was cut.
OpenHasFiles == \A n \in Notes : note[n] = "open" => disk[n] = "whole" \/ rec[n]
\* Nor a taken note's, until its taker has them all.
TakenHasFiles == \A n \in Notes : note[n] = "taken" /\ ~got[n] => disk[n] = "whole"
\* No orphan: while the server runs, a directory is a note's, or a running job's that will settle it.
NoOrphan == up = "up" => \A n \in Notes :
    disk[n] # "none" => \/ note[n] \in {"open", "taken"}
                        \/ job[n] = "staged"
\* And the store holds no file once the server runs.
StoreIsFlat == up = "up" => \A n \in Notes : ~rec[n]
=============================================================================
