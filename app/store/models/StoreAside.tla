----------------------------- MODULE StoreAside -----------------------------
(***************************************************************************)
(* What an open does with a log that was damaged on the disk (journal.cpp  *)
(* open, store.cpp Store::open): the log, its floor, the snapshot.         *)
(*                                                                         *)
(* A change is acknowledged once its batch and a floor that names it are   *)
(* durable. The disk may then damage any batch, lose the end of the log or *)
(* damage the floor, and power may go at any step of the open that finds   *)
(* it. The open copies what it will let go of, and writes a note of what   *)
(* is lost; then it takes a snapshot of what is left under a number past   *)
(* every lost one; and only then is the log emptied and the store open.    *)
(* Every open says the note until a person was told and that is stored.    *)
(*                                                                         *)
(* NeverSilent    a lost change is named by a note told, or still to tell. *)
(* NoNumberTwice  no number is ever given to two changes, so one who has   *)
(*                seen a lost change can tell: the store has a number past *)
(*                it that begins with a snapshot.                          *)
(* KeptWhole      the bytes of a lost change are kept, unless the disk     *)
(*                itself lost them.                                        *)
(* NotEmptied     an empty store is never made of a full one.              *)
(* Settles        the store opens, or is refused because nothing comes     *)
(*                before the damage; that writes nothing.                  *)
(*                                                                         *)
(* Bug = "none"       the open above.                                      *)
(* Bug = "notelast"   the snapshot is taken before the note is written.    *)
(* Bug = "noteheld"   the note is only in the memory of that open.         *)
(* Bug = "nofloor"    the floor is not looked at: an end that is missing   *)
(*                    or torn is taken for a write nobody was told of.     *)
(* Bug = "toldfirst"  the note is put away before the line is stored.      *)
(* Bug = "sameseq"    the snapshot goes by the last number that is left.   *)
(* Bug = "noaside"    the damaged part is not copied.                      *)
(* Bug = "empties"    with nothing before the damage it opens empty.       *)
(* Bug = "refuse"     a log shorter than its floor is refused.             *)
(* Bug = "goeson"     a snapshot whose log cannot be emptied leaves the    *)
(*                    store open.                                          *)
(*                                                                         *)
(* Not in it: a damaged snapshot and a newer build's format, which are     *)
(* refused before anything is looked at. Nor a floor that is gone          *)
(* altogether, which with no header readable is told of, and beside a log  *)
(* that reads whole cannot be told from a store that has just begun; nor a *)
(* log put back by hand. store_aside_test.cpp has all of these. A copy or  *)
(* a note takes its name only when it is whole, so there is no half one.   *)
(* StoreAsideTrace.tla checks the real store's steps against this.         *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Bug, MaxSaves, MaxCrash, MaxHurt,
    UnsureGap   \* past more numbers than could be lost with nothing to tell of them: at least MaxSaves here, and in the store
                \* more than a log holds before it is emptied

VARIABLES
    log,        \* the durable log: a sequence of [seq, ok]
    snap,       \* the snapshot: [seq, has], seq 0 when there is none
    tail,       \* a batch is written and not yet acknowledged: 0 or its number
    floor,      \* the highest number the floor names; 0: no floor; -1: it cannot be read
    acked,      \* every number acknowledged, or found whole by an open
    notes,      \* the numbers a note on the disk names, and nobody was told of yet
    nnotes,     \* how many such notes there are
    held,       \* the numbers the open store will tell of
    told,       \* the numbers a person was told of, stored
    aside,      \* the numbers of the batches whose bytes were copied
    gone,       \* the numbers whose batches the disk itself lost
    pc,         \* down, found, noted, snapped, open, refused; compacted: an ordinary snapshot is taken, the log not yet emptied
    next,       \* the number the open in progress goes on at
    crashes, hurts

vars == <<log, snap, tail, floor, acked, notes, nnotes, held, told, aside, gone, pc, next, crashes, hurts>>

Max(S) == IF S = {} THEN 0 ELSE CHOOSE x \in S : \A y \in S : y <= x
Seqs(l) == {l[i].seq : i \in 1..Len(l)}
P == LET bad == {i \in 1..Len(log) : ~log[i].ok}
     IN IF bad = {} THEN Len(log) ELSE (CHOOSE i \in bad : \A j \in bad : i <= j) - 1
First == IF P = 0 THEN 0 ELSE log[1].seq
Kept == IF P = 0 THEN 0 ELSE log[P].seq
\* The prefix does not continue the snapshot.
Apart == P > 0 /\ (Kept < snap.seq \/ First > snap.seq + 1)
Prefix == IF Apart THEN {} ELSE {log[i].seq : i \in 1..P}
Has == snap.has \cup {n \in Prefix : n > snap.seq}
Cur == Max({snap.seq} \cup Prefix)

Init ==
    /\ log = <<>> /\ snap = [seq |-> 0, has |-> {}] /\ tail = 0 /\ floor = 0
    /\ acked = {} /\ notes = {} /\ nnotes = 0 /\ held = {} /\ told = {} /\ aside = {} /\ gone = {}
    /\ pc = "open" /\ next = 0 /\ crashes = 0 /\ hurts = 0

(* ---- The open store ---- *)

Write ==
    /\ pc = "open" /\ tail = 0 /\ Cardinality(acked) < MaxSaves
    /\ tail' = Cur + 1
    /\ log' = Append(log, [seq |-> Cur + 1, ok |-> TRUE])
    /\ UNCHANGED <<snap, floor, acked, notes, nnotes, held, told, aside, gone, pc, next, crashes, hurts>>
\* The floor that names it is durable: only now is it acknowledged.
Ack ==
    /\ pc = "open" /\ tail # 0
    /\ floor' = tail /\ acked' = acked \cup {tail} /\ tail' = 0
    /\ UNCHANGED <<log, snap, notes, nnotes, held, told, aside, gone, pc, next, crashes, hurts>>
\* An ordinary snapshot, and then the log is emptied. The floor stays.
Compact ==
    /\ pc = "open" /\ tail = 0 /\ Cur > snap.seq
    /\ snap' = [seq |-> Cur, has |-> Has] /\ pc' = "compacted"
    /\ UNCHANGED <<log, tail, floor, acked, notes, nnotes, held, told, aside, gone, next, crashes, hurts>>
Compacted ==
    /\ pc = "compacted" /\ pc' = "open" /\ log' = <<>>
    /\ UNCHANGED <<snap, tail, floor, acked, notes, nnotes, held, told, aside, gone, next, crashes, hurts>>
\* The disk can neither make an empty log nor cut the old one, after a snapshot or in the open that takes one: nothing more is
\* saved, and the store is down until it is opened again. (At an open that finds such a log and cannot empty it the store stays
\* down as it was.)
EmptyFails ==
    /\ pc \in {"compacted", "snapped"} /\ crashes < MaxCrash /\ crashes' = crashes + 1
    /\ IF Bug = "goeson" THEN pc' = "open" /\ UNCHANGED <<held, next>> ELSE pc' = "down" /\ held' = {} /\ next' = 0
    /\ UNCHANGED <<log, snap, tail, floor, acked, notes, nnotes, told, aside, gone, hurts>>
\* The line is in a conversation, and stored; then the note is put away. A crash between says it twice.
Tell ==
    /\ pc = "open" /\ tail = 0 /\ Bug # "toldfirst" /\ held # {} /\ ~(held \subseteq told)
    /\ told' = told \cup held
    /\ UNCHANGED <<log, snap, tail, floor, acked, notes, nnotes, held, aside, gone, pc, next, crashes, hurts>>
PutAway ==
    /\ pc = "open" /\ tail = 0 /\ nnotes > 0 /\ (held \subseteq told \/ Bug = "toldfirst")
    /\ notes' = {} /\ nnotes' = 0
    /\ held' = IF Bug = "toldfirst" THEN held ELSE {}
    /\ UNCHANGED <<log, snap, tail, floor, acked, told, aside, gone, pc, next, crashes, hurts>>

(* ---- What happens to it ---- *)

\* A batch that was being written is whole, torn or gone; a floor may name it already, or not.
PowerCut ==
    /\ pc # "down" /\ crashes < MaxCrash
    /\ crashes' = crashes + 1
    /\ pc' = "down" /\ held' = {} /\ next' = 0 /\ tail' = 0
    /\ IF tail = 0 THEN UNCHANGED <<log, floor>>
       ELSE \/ /\ log' = SubSeq(log, 1, Len(log) - 1) /\ UNCHANGED floor
            \/ /\ log' = [log EXCEPT ![Len(log)].ok = FALSE] /\ UNCHANGED floor
            \/ /\ UNCHANGED log /\ floor' \in {floor, tail}
    /\ UNCHANGED <<snap, acked, notes, nnotes, told, aside, gone, hurts>>
HurtBatch(i) ==
    /\ log[i].ok /\ log' = [log EXCEPT ![i].ok = FALSE] /\ UNCHANGED <<floor, gone>>
HurtEnd(n) ==
    /\ log' = SubSeq(log, 1, n) /\ gone' = gone \cup {log[i].seq : i \in (n + 1)..Len(log)} /\ UNCHANGED floor
HurtFloor == floor > 0 /\ floor' = -1 /\ UNCHANGED <<log, gone>>
Hurting == /\ pc = "down" /\ hurts < MaxHurt /\ hurts' = hurts + 1
           /\ UNCHANGED <<snap, tail, acked, notes, nnotes, held, told, aside, pc, next, crashes>>
Hurt == Hurting /\ (\/ \E i \in 1..Len(log) : HurtBatch(i)
                    \/ \E n \in 0..(Len(log) - 1) : HurtEnd(n)
                    \/ HurtFloor)

(* ---- The open, a step at a time ---- *)

Later == \E i \in (P + 1)..Len(log) : log[i].ok
Named == IF floor > snap.seq THEN floor ELSE 0
Damaged == Later \/ Apart \/ (Bug # "nofloor" /\ (floor = -1 \/ Named > Kept))
\* Of the batches past the break the whole ones count, and the broken one itself, whose header is read: a torn one further on
\* was never acknowledged, or the floor names it.
Highest == Max({Named, Cur} \cup {log[i].seq : i \in {j \in 1..Len(log) : log[j].ok \/ j = P + 1}})
\* A change in the log that the snapshot has too: nothing was saved after that snapshot, for its log was never emptied.
Before == /\ Highest <= snap.seq
          /\ \E i \in 1..Len(log) : (log[i].ok \/ i = P + 1) /\ log[i].seq <= snap.seq
Unsure == floor = -1 /\ ~Before
\* What a note names. One that says that changes saved last may be missing names all past what is left.
Lost == {n \in acked : n > Cur /\ (Unsure \/ n <= Highest)}
CutOff == IF Apart THEN Seqs(log) ELSE {log[i].seq : i \in (P + 1)..Len(log)}

\* A batch that was whole and never acknowledged is the store's now, and the floor names it (protect_recovered_log).
Recovered == /\ floor' = IF Kept > snap.seq /\ Kept > Named THEN Kept ELSE floor
             /\ acked' = acked \cup Has

Find ==
    /\ pc = "down"
    /\ (Bug = "refuse" => Named <= Max(Seqs(log)))
    /\ IF ~Damaged
       THEN \* A torn end that was never acknowledged is cut in place. A log that the snapshot has all of is emptied.
            /\ pc' = "open" /\ log' = (IF Kept <= snap.seq THEN <<>> ELSE SubSeq(log, 1, P)) /\ held' = notes /\ Recovered /\ UNCHANGED <<next, aside>>
       ELSE IF Cur = 0 /\ Bug # "empties"
       THEN pc' = "refused" /\ UNCHANGED <<log, floor, acked, held, next, aside>>
       ELSE IF Highest <= Cur /\ ~Unsure
       THEN \* All of it is in the snapshot: copied, and nobody is told.
            /\ pc' = "open" /\ log' = (IF Apart \/ Kept <= snap.seq THEN <<>> ELSE SubSeq(log, 1, P)) /\ held' = notes
            /\ aside' = aside \cup CutOff /\ acked' = acked \cup Has /\ UNCHANGED next
            /\ floor' = IF floor = -1 THEN snap.seq ELSE IF Kept > snap.seq /\ Kept > Named THEN Kept ELSE floor
       ELSE /\ pc' = IF Bug = "notelast" THEN "noted" ELSE "found"
            /\ next' = IF Bug = "sameseq" THEN Cur ELSE Highest + (IF Unsure THEN UnsureGap ELSE 1)
            /\ UNCHANGED <<log, floor, acked, held, aside>>
    /\ UNCHANGED <<snap, tail, notes, nnotes, told, gone, crashes, hurts>>
\* The copy and the note, durable together with their directory. A stop before that may leave either alone, and finds the
\* damage again.
Note ==
    /\ pc = "found" /\ pc' = "noted"
    /\ aside' = IF Bug = "noaside" THEN aside ELSE aside \cup CutOff
    /\ IF Bug = "noteheld" THEN held' = Lost /\ UNCHANGED <<notes, nnotes>>
       ELSE /\ notes' = notes \cup Lost /\ UNCHANGED held
            /\ nnotes' \in {nnotes, nnotes + 1}      \* one with the same words is there from an earlier try
    /\ UNCHANGED <<log, snap, tail, floor, acked, told, gone, next, crashes, hurts>>
\* Before anything can be acknowledged again: Store::open gives no store to anybody until this is on the disk.
Past ==
    /\ pc = "noted" /\ pc' = "snapped"
    /\ snap' = [seq |-> next, has |-> Has]
    /\ held' = held \cup (IF Bug = "notelast" THEN Lost ELSE {})
    /\ floor' \in {floor, IF floor = -1 THEN next ELSE floor}       \* one that cannot be read is written anew, before the log goes
    /\ acked' = acked \cup Has
    /\ UNCHANGED <<log, tail, notes, nnotes, told, aside, gone, next, crashes, hurts>>
Empty ==
    /\ pc = "snapped" /\ pc' = "open" /\ log' = <<>>
    /\ floor' = IF floor = -1 THEN snap.seq ELSE floor
    /\ notes' = IF Bug = "notelast" THEN notes \cup held ELSE notes
    /\ nnotes' = IF Bug = "notelast" THEN nnotes + 1 ELSE nnotes
    /\ held' = notes' \cup held
    /\ UNCHANGED <<snap, tail, acked, told, aside, gone, next, crashes, hurts>>

Open == Find \/ Note \/ Past \/ Empty
Next == Write \/ Ack \/ Compact \/ Compacted \/ EmptyFails \/ Tell \/ PutAway \/ PowerCut \/ Hurt \/ Open
Spec == Init /\ [][Next]_vars /\ WF_vars(Open) /\ WF_vars(Compacted) /\ WF_vars(Ack) /\ WF_vars(Tell) /\ WF_vars(PutAway)

(* ---- What holds ---- *)

TypeOK ==
    /\ pc \in {"down", "found", "noted", "snapped", "open", "refused", "compacted"}
    /\ floor \in Int /\ tail \in Int /\ snap.seq \in Int
    /\ \A n \in acked : n > 0
Missing == {n \in acked : n \notin Has}
NeverSilent == pc = "open" => \A n \in Missing : n \in held \/ n \in told
\* What was lost is below the snapshot's number, and what is written next is past every number there was.
NoNumberTwice == pc = "open" => /\ \A n \in Missing : n < snap.seq
                                /\ \A n \in acked : n <= Cur
KeptWhole == pc = "open" => \A n \in Missing : n \in aside \/ n \in gone
NotEmptied == pc = "open" /\ acked # {} => Has # {}
\* The open store is what the snapshot has and what follows it, without a gap, and nothing of what the snapshot has.
NoGap == pc = "open" /\ tail = 0 => \A i \in 1..Len(log) : log[i].ok /\ log[i].seq = snap.seq + i
RefusedIsWhole == pc = "refused" => snap.seq = 0 /\ Has = {}
Settles == <>[](pc \in {"open", "refused"})
AllTold == <>[](pc = "refused" \/ \A n \in Missing : n \in told)
=============================================================================
