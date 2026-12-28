----------------------------- MODULE StoreAside -----------------------------
(***************************************************************************)
(* The log's floor, and a log that was damaged on the disk (journal.cpp).  *)
(*                                                                         *)
(* A change is acknowledged once its batch and a floor that names it are   *)
(* durable. The disk may then damage any batch, lose the end of the log or *)
(* damage the floor, and power may go at any step of the open that finds   *)
(* it. The open keeps what it cuts aside, writes a note of what is lost,   *)
(* and only then lowers the floor and cuts the log; the note is said by     *)
(* every open until a person was told and that is stored.                  *)
(*                                                                         *)
(* NeverSilent: an acknowledged change that the open store does not hold   *)
(* is named by a note a person was told of or is still to be told of.      *)
(* Opens: whatever was damaged, the store is open in the end.              *)
(*                                                                         *)
(* Bug = "none"       the recovery above.                                  *)
(* Bug = "notelast"   the log is cut before the note is written.           *)
(* Bug = "noteheld"   the note is only in the memory of that open.         *)
(* Bug = "nofloor"    the floor is not looked at: an end that is missing   *)
(*                    or torn is taken for a write nobody was told of.     *)
(* Bug = "toldfirst"  the note is put away before the line is stored.      *)
(* Bug = "floorgone"  the floor is taken away before the cut, not lowered. *)
(* Bug = "refuse"     a log shorter than its floor is refused.             *)
(*                                                                         *)
(* No snapshot is in it: a damaged one is refused, and the changes it      *)
(* holds are not the log's to lose.                                        *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS Bug, MaxSeq, MaxCrash, MaxHurt

VARIABLES
    log,        \* the durable log: a sequence of [seq, era, ok]. The era tells two changes with one number apart: a
                \* number that was lost is used again
    tail,       \* a batch is written and not yet acknowledged: 0 or its number
    floor,      \* the highest number the floor names; 0: no floor; -1: it cannot be read
    acked,      \* the changes acknowledged: [seq, era]
    notes,      \* the changes a note on the disk names, and nobody was told of yet
    held,       \* the same, only in this open's memory (Bug "noteheld", and what an open will say)
    told,       \* the changes a person was told of, stored
    aside,      \* the numbers of the batches whose bytes were kept
    pc,         \* down, found, asided, noted, unfloored, open
    lost,       \* what the open in progress found to be missing
    crashes, hurts

vars == <<log, tail, floor, acked, notes, held, told, aside, pc, lost, crashes, hurts>>

Prefix(l) == LET bad == {i \in 1..Len(l) : ~l[i].ok}
             IN IF bad = {} THEN Len(l) ELSE (CHOOSE i \in bad : \A j \in bad : i <= j) - 1
Change(b) == [seq |-> b.seq, era |-> b.era]
Held(l) == {Change(l[i]) : i \in 1..Prefix(l)}
Last(l) == IF Prefix(l) = 0 THEN 0 ELSE l[Prefix(l)].seq
Max(S) == IF S = {} THEN 0 ELSE CHOOSE x \in S : \A y \in S : y <= x
Whole(l) == Prefix(l) = Len(l)

Init ==
    /\ log = <<>> /\ tail = 0 /\ floor = 0
    /\ acked = {} /\ notes = {} /\ held = {} /\ told = {} /\ aside = {}
    /\ pc = "open" /\ lost = {} /\ crashes = 0 /\ hurts = 0

(* ---- The open store ---- *)

Write ==
    /\ pc = "open" /\ tail = 0 /\ Last(log) < MaxSeq
    /\ tail' = Last(log) + 1
    /\ log' = Append(log, [seq |-> tail', era |-> crashes, ok |-> TRUE])
    /\ UNCHANGED <<floor, acked, notes, held, told, aside, pc, lost, crashes, hurts>>
\* The floor that names it is durable: only now is it acknowledged.
Ack ==
    /\ pc = "open" /\ tail # 0
    /\ floor' = tail /\ acked' = acked \cup {Change(log[Len(log)])} /\ tail' = 0
    /\ UNCHANGED <<log, notes, held, told, aside, pc, lost, crashes, hurts>>
\* The line is in a conversation, and stored; then the note is put away. A crash between says it twice.
Tell ==
    /\ pc = "open" /\ Bug # "toldfirst" /\ held # {} /\ ~(held \subseteq told)
    /\ told' = told \cup held
    /\ UNCHANGED <<log, tail, floor, acked, notes, held, aside, pc, lost, crashes, hurts>>
PutAway ==
    /\ pc = "open" /\ held # {} /\ (held \subseteq told \/ Bug = "toldfirst")
    /\ notes' = {}
    /\ held' = IF Bug = "toldfirst" THEN held ELSE {}
    /\ UNCHANGED <<log, tail, floor, acked, told, aside, pc, lost, crashes, hurts>>

(* ---- What happens to it ---- *)

\* A batch that was being written is whole, torn or gone; a floor may name it already, or not.
PowerCut ==
    /\ pc # "down" /\ crashes < MaxCrash
    /\ crashes' = crashes + 1
    /\ pc' = "down" /\ held' = {} /\ lost' = {} /\ tail' = 0
    /\ IF tail = 0 THEN UNCHANGED <<log, floor>>
       ELSE \/ /\ log' = SubSeq(log, 1, Len(log) - 1) /\ UNCHANGED floor
            \/ /\ log' = [log EXCEPT ![Len(log)].ok = FALSE] /\ UNCHANGED floor
            \/ /\ UNCHANGED log /\ floor' \in {floor, tail}
    /\ UNCHANGED <<acked, notes, told, aside, hurts>>
Hurt ==
    /\ pc = "down" /\ hurts < MaxHurt /\ hurts' = hurts + 1
    /\ \/ \E i \in 1..Len(log) : log[i].ok /\ log' = [log EXCEPT ![i].ok = FALSE] /\ UNCHANGED floor
       \/ \E n \in 0..(Len(log) - 1) : log' = SubSeq(log, 1, n) /\ UNCHANGED floor
       \/ floor > 0 /\ floor' = -1 /\ UNCHANGED log
    /\ UNCHANGED <<tail, acked, notes, held, told, aside, pc, lost, crashes>>

(* ---- The open, a step at a time ---- *)

\* What the floor and the batches after the break say was there. A floor that cannot be read names nothing: then a note
\* says that changes saved last may be missing, which is all of them past the whole prefix (MaxSeq stands for that).
Known == IF floor = -1 THEN MaxSeq ELSE Max({floor} \cup {log[i].seq : i \in 1..Len(log)})
Later == \E i \in (Prefix(log) + 1)..Len(log) : log[i].ok
Damaged == \/ Later
           \/ Bug # "nofloor" /\ (floor = -1 \/ floor > Last(log))
Find ==
    /\ pc = "down"
    /\ (Bug = "refuse" => floor <= (IF Len(log) = 0 THEN 0 ELSE log[Len(log)].seq))
    /\ IF Damaged
       THEN /\ pc' = IF Bug = "notelast" THEN "noted" ELSE "found"
            /\ lost' = {c \in acked : c.seq > Last(log) /\ c.seq <= Known}
            /\ UNCHANGED <<log, held>>
       ELSE \* A torn end that was never acknowledged is cut in place.
            /\ pc' = "open" /\ lost' = {} /\ log' = SubSeq(log, 1, Prefix(log)) /\ held' = notes
    /\ UNCHANGED <<tail, floor, acked, notes, told, aside, crashes, hurts>>
Aside ==
    /\ pc = "found" /\ pc' = "asided"
    /\ aside' = aside \cup {log[i].seq : i \in (Prefix(log) + 1)..Len(log)}
    /\ UNCHANGED <<log, tail, floor, acked, notes, held, told, lost, crashes, hurts>>
Note ==
    /\ pc = "asided" /\ pc' = "noted"
    /\ IF Bug = "noteheld" THEN UNCHANGED notes ELSE notes' = notes \cup lost
    /\ UNCHANGED <<log, tail, floor, acked, held, told, aside, lost, crashes, hurts>>
\* Lowered in one step to what is kept, never taken away: the disk may damage that too before the store is open.
LowerFloor ==
    /\ pc = "noted" /\ pc' = "unfloored"
    /\ floor' = IF Bug = "floorgone" THEN 0 ELSE Last(log)
    /\ UNCHANGED <<log, tail, acked, notes, held, told, aside, lost, crashes, hurts>>
\* The cut; then the floor of what is kept (protect_recovered_log), and the store is open.
Cut ==
    /\ pc = "unfloored" /\ pc' = "open"
    /\ log' = SubSeq(log, 1, Prefix(log))
    /\ floor' = Last(log)
    /\ IF Bug = "notelast" THEN notes' = notes \cup lost ELSE UNCHANGED notes
    /\ held' = notes' \cup (IF Bug = "noteheld" THEN lost ELSE {})
    /\ lost' = {}
    /\ UNCHANGED <<tail, acked, told, aside, crashes, hurts>>
\* Bug "notelast": the cut is durable, and the note that was to follow is not there yet.
CutUnsaid ==
    /\ Bug = "notelast" /\ pc = "unfloored" /\ crashes < MaxCrash
    /\ crashes' = crashes + 1 /\ pc' = "down" /\ lost' = {} /\ held' = {}
    /\ log' = SubSeq(log, 1, Prefix(log))
    /\ UNCHANGED <<tail, floor, acked, notes, told, aside, hurts>>

Open == Find \/ Aside \/ Note \/ LowerFloor \/ Cut
Next == Write \/ Ack \/ Tell \/ PutAway \/ PowerCut \/ Hurt \/ Open \/ CutUnsaid
Spec == Init /\ [][Next]_vars /\ WF_vars(Open) /\ WF_vars(Tell) /\ WF_vars(PutAway)

(* ---- What holds ---- *)

TypeOK ==
    /\ pc \in {"down", "found", "asided", "noted", "unfloored", "open"}
    /\ floor \in -1..MaxSeq /\ tail \in 0..MaxSeq
    /\ \A c \in acked \cup notes \cup told : c.seq \in 1..MaxSeq /\ c.era \in 0..MaxCrash
NeverSilent == pc = "open" => \A n \in acked : n \in Held(log) \/ n \in held \/ n \in told
\* The open store is a whole prefix: nothing after a gap is in it.
NoGap == pc = "open" => \A i \in 1..Len(log) : log[i].ok /\ log[i].seq = i
Opens == <>[](pc = "open")
AllTold == <>[](\A n \in acked : n \in Held(log) \/ n \in told)
=============================================================================
