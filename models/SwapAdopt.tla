----------------------------- MODULE SwapAdopt -----------------------------
(***************************************************************************)
(* The swap record's sessions (src/server/drivers.h swappable,            *)
(* swapSessions, adopt; docs/builds.md "The swap").                        *)
(*                                                                         *)
(* A server swapping writes each driver it supervises into the swap        *)
(* record and execs the target, which adopts them from the record. A       *)
(* target that refuses the record execs the build it came from back, and   *)
(* that one adopts them again; one that cannot take it either ends, and    *)
(* every driver with it, as at a crash.                                    *)
(*                                                                         *)
(* A session can be archived (Command-W: a close that says "archive")      *)
(* while its driver lives: the store closes it, and its driver is told to  *)
(* end; its supervisor stays in the drivers after the driver has exited.   *)
(* The store finds no closed session. An entry of the record can also be   *)
(* one that does not adopt for itself (its reader state does not restore:  *)
(* `bad`, chosen at the exec).                                             *)
(*                                                                         *)
(* So: no swap point while a closed session's driver is still ending (its  *)
(* process would go into the new image unowned: NoOrphan); the record      *)
(* names only open sessions (RecordHeld); and an entry the image cannot    *)
(* adopt is dropped, its driver ended, the rest adopted, so no entry costs *)
(* another session's driver (SwapKeepsAdoptable).                          *)
(*                                                                         *)
(* Bug puts back the code before 2026-12-05 (the studio, 02:24: session 6  *)
(* archived at 02:17, named in the record; both images refused it and      *)
(* every driver ended):                                                    *)
(*   record_closed  the record names a closed session's supervisor         *)
(*                  (RecordHeld)                                           *)
(*   all_or_none    one entry not adopted refuses the whole record         *)
(*                  (SwapKeepsAdoptable, through a bad entry)              *)
(*   before         both: the studio's failure (SwapKeepsAdoptable)        *)
(*   closed_live    a swap point while a closed session's driver is still  *)
(*                  ending (NoOrphan)                                      *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Sessions, Bug

ASSUME Bug \in {"none", "record_closed", "all_or_none", "before", "closed_live"}

RecordClosed == Bug \in {"record_closed", "before"}
Strict == Bug \in {"all_or_none", "before"}

VARIABLES
    open,     \* [Sessions -> BOOLEAN]: the store holds the session (not closed)
    slot,     \* [Sessions -> BOOLEAN]: the drivers keep a supervisor for it
    proc,     \* [Sessions -> {"none", "live", "ending"}]: its driver process
    img,      \* "serving", "exec" (the target adopting), "back" (the build before, exec'd back), "down"
    record,   \* the sessions the swap record names
    bad,      \* the record's entries that do not adopt for themselves (their reader state)
    orphan,   \* ghost: a driver process went into an image that holds no supervisor for it
    cut       \* ghost: a driver the image could have adopted was ended by the swap

vars == <<open, slot, proc, img, record, bad, orphan, cut>>

TypeOK ==
    /\ open \in [Sessions -> BOOLEAN]
    /\ slot \in [Sessions -> BOOLEAN]
    /\ proc \in [Sessions -> {"none", "live", "ending"}]
    /\ img \in {"serving", "exec", "back", "down"}
    /\ record \subseteq Sessions /\ bad \subseteq record
    /\ orphan \in BOOLEAN /\ cut \in BOOLEAN

Init ==
    /\ open \in [Sessions -> BOOLEAN]
    /\ slot = [s \in Sessions |-> FALSE]
    /\ proc = [s \in Sessions |-> "none"]
    /\ img = "serving"
    /\ record = {} /\ bad = {}
    /\ orphan = FALSE /\ cut = FALSE

\* A prompt starts the session's driver.
Start(s) ==
    /\ img = "serving" /\ open[s] /\ proc[s] = "none"
    /\ slot' = [slot EXCEPT ![s] = TRUE]
    /\ proc' = [proc EXCEPT ![s] = "live"]
    /\ UNCHANGED <<open, img, record, bad, orphan, cut>>

\* The archive: the store closes the session at once, its driver is told to end (Drivers::closed).
Archive(s) ==
    /\ img = "serving" /\ open[s]
    /\ open' = [open EXCEPT ![s] = FALSE]
    /\ proc' = [proc EXCEPT ![s] = IF proc[s] = "live" THEN "ending" ELSE proc[s]]
    /\ UNCHANGED <<slot, img, record, bad, orphan, cut>>

\* The ending driver exits and is collected; its supervisor stays.
Exit(s) ==
    /\ img = "serving" /\ proc[s] = "ending"
    /\ proc' = [proc EXCEPT ![s] = "none"]
    /\ UNCHANGED <<open, slot, img, record, bad, orphan, cut>>

\* The swap point (Drivers::swappable) and the record (swapSessions); the exec.
Swappable == Bug = "closed_live" \/ \A s \in Sessions : open[s] \/ proc[s] = "none"

Exec ==
    /\ img = "serving" /\ Swappable
    /\ record' = {s \in Sessions : slot[s] /\ (open[s] \/ RecordClosed)}
    /\ \E b \in SUBSET {s \in record' : proc[s] = "live"} : bad' = b
    /\ orphan' = (orphan \/ \E s \in Sessions : proc[s] # "none" /\ s \notin record')
    /\ img' = "exec"
    /\ UNCHANGED <<open, slot, proc, cut>>

Unadoptable == {s \in record : ~open[s] \/ s \in bad}

\* The image adopts: an entry it cannot adopt is dropped and its driver ended; every other adopted; the drivers keep
\* only what the record named.
Adopt ==
    /\ img \in {"exec", "back"}
    /\ (~Strict \/ Unadoptable = {})
    /\ proc' = [s \in Sessions |-> IF s \in Unadoptable THEN "none" ELSE proc[s]]
    /\ slot' = [s \in Sessions |-> s \in record /\ s \notin Unadoptable]
    /\ img' = "serving" /\ record' = {} /\ bad' = {}
    /\ UNCHANGED <<open, orphan, cut>>

\* The target refuses the record (for one entry, under Strict; or for a reason of its own: its formats, the exec):
\* the build before is exec'd back with the same record.
Refuse ==
    /\ img = "exec"
    /\ img' = "back"
    /\ UNCHANGED <<open, slot, proc, record, bad, orphan, cut>>

\* The build gone back cannot take it either: it ends, every driver with it, as at a crash.
Ends ==
    /\ img = "back" /\ Strict /\ Unadoptable # {}
    /\ cut' = (cut \/ \E s \in record \ Unadoptable : proc[s] = "live")
    /\ proc' = [s \in Sessions |-> "none"]
    /\ slot' = [s \in Sessions |-> FALSE]
    /\ img' = "down" /\ record' = {} /\ bad' = {}
    /\ UNCHANGED <<open, orphan>>

\* The supervisor starts the server again.
Restart ==
    /\ img = "down"
    /\ img' = "serving"
    /\ UNCHANGED <<open, slot, proc, record, bad, orphan, cut>>

Next ==
    \/ \E s \in Sessions : Start(s) \/ Archive(s) \/ Exit(s)
    \/ Exec \/ Adopt \/ Refuse \/ Ends \/ Restart

Spec == Init /\ [][Next]_vars

\* The record names only sessions the store holds.
RecordHeld == img \in {"exec", "back"} => \A s \in record : open[s]
\* No driver the image could adopt is ended by the swap: one entry that cannot be adopted costs only itself.
SwapKeepsAdoptable == ~cut
\* No driver process goes into an image that has no supervisor for it.
NoOrphan == ~orphan

=============================================================================
