-------------------------- MODULE AppSessionRecord --------------------------
(* How the store keeps a session's transcript (app/drivers/session_record.h), *)
(* and that a server that dies between any two of its writes finds the last   *)
(* transcript that was committed, whole. A transaction is one step here: the  *)
(* store's own model (app/store/models/AppStore.tla) is that it is atomic.    *)
EXTENDS Naturals, Sequences

CONSTANTS Items,      \* what an entry may say
          MaxLen, MaxGen,
          Fault       \* "none"; "inplace": a whole transcript is written over the generation the log names;
                      \* "early": the log names the new generation before its entries are there; "tidyfirst": the old
                      \* one is erased before the log names the new; "mark": a changed entry is taken for the store's

None == 0             \* no entry; not an item

VARIABLES
    inside,     \* the session record's own transcript: an older build's, <<None>> where the word is not in it
    gen, count, \* the log's record; generation 0: there is none
    ent,        \* the entries, by generation and position
    mem,        \* the transcript the manager holds
    same,       \* its first entries that are the store's
    known,      \* and whether it knows what the store holds
    phase,      \* "idle"; "whole": a whole transcript is on its way into the next generation; "tidy": the old one goes
    at,         \* the pieces of it written
    truth       \* the last transcript committed

vars == <<inside, gen, count, ent, mem, same, known, phase, at, truth>>

Gens == 1..MaxGen
Min(a, b) == IF a < b THEN a ELSE b
Absent == <<None>>
Log == IF gen = 0 THEN <<>> ELSE [k \in 1..count |-> ent[gen][k]]
Inside == IF inside = Absent THEN <<>> ELSE inside
\* What a server that opens the store finds.
Reads == Log \o Inside

Init == /\ inside \in {Absent} \cup UNION {[1..n -> Items] : n \in 0..MaxLen}      \* new, or an older build's store
        /\ gen = 0 /\ count = 0 /\ ent = [g \in Gens |-> [k \in 1..MaxLen |-> None]]
        /\ mem = Inside /\ same = 0 /\ known = FALSE /\ phase = "idle" /\ at = 0 /\ truth = Inside

Change(new, from) == /\ phase = "idle" /\ Len(new) <= MaxLen /\ mem' = new
                     /\ same' = IF Fault = "mark" THEN Min(same, Len(new)) ELSE Min(same, from)
                     /\ UNCHANGED <<inside, gen, count, ent, known, phase, at, truth>>
Push(x) == Change(Append(mem, x), Len(mem))
Insert(k, x) == k \in 1..Len(mem) /\ Change(SubSeq(mem, 1, k - 1) \o <<x>> \o SubSeq(mem, k, Len(mem)), k - 1)
Edit(k, x) == k \in 1..Len(mem) /\ mem[k] # x /\ Change([mem EXCEPT ![k] = x], k - 1)
Cut(n) == n < Len(mem) /\ Change(SubSeq(mem, 1, n), n)
\* A fresh conversation under the same id: a list the store knows nothing of.
Fresh == /\ phase = "idle" /\ mem' = <<>> /\ same' = 0 /\ known' = FALSE
         /\ UNCHANGED <<inside, gen, count, ent, phase, at, truth>>

Kept == inside' = Absent /\ truth' = mem /\ same' = Len(mem) /\ known' = TRUE

Commit == /\ phase = "idle" /\ known
          /\ ent' = [ent EXCEPT ![gen] = [k \in 1..MaxLen |->
                        IF k <= same THEN @[k] ELSE IF k <= Len(mem) THEN mem[k] ELSE IF k <= count THEN None ELSE @[k]]]
          /\ count' = Len(mem) /\ Kept /\ UNCHANGED <<gen, mem, phase, at>>

Next1 == IF Fault = "inplace" /\ gen # 0 THEN gen ELSE gen + 1
Begin == /\ phase = "idle" /\ ~known /\ gen < MaxGen /\ phase' = "whole" /\ at' = 0
         /\ IF Fault = "early" THEN gen' = Next1 /\ count' = Len(mem) ELSE UNCHANGED <<gen, count>>
         /\ ent' = IF Fault = "tidyfirst" /\ gen # 0 THEN [ent EXCEPT ![gen] = [k \in 1..MaxLen |-> None]] ELSE ent
         /\ UNCHANGED <<inside, mem, same, known, truth>>
Target == IF Fault = "early" THEN gen ELSE Next1
Piece == /\ phase = "whole" /\ at < Len(mem) /\ at' = at + 1
         /\ ent' = [ent EXCEPT ![Target][at + 1] = mem[at + 1]]
         /\ UNCHANGED <<inside, gen, count, mem, same, known, phase, truth>>
Name == /\ phase = "whole"
        /\ ent' = [ent EXCEPT ![Target] = [k \in 1..MaxLen |-> IF k > at /\ k <= Len(mem) THEN mem[k] ELSE @[k]]]
        /\ gen' = Target /\ count' = Len(mem) /\ Kept
        /\ phase' = (IF gen # 0 /\ gen' # gen THEN "tidy" ELSE "idle") /\ UNCHANGED <<mem, at>>
Tidy == /\ phase = "tidy" /\ phase' = "idle"
        /\ ent' = [ent EXCEPT ![gen - 1] = [k \in 1..MaxLen |-> None]]
        /\ UNCHANGED <<inside, gen, count, mem, same, known, at, truth>>

\* The server ends, at any moment, and this build opens the store: what is nobody's goes.
Open == /\ mem' = Reads /\ same' = Len(Log) /\ known' = (gen # 0) /\ phase' = "idle" /\ at' = 0
        /\ ent' = [g \in Gens |-> [k \in 1..MaxLen |-> IF g = gen /\ k <= count THEN ent[g][k] ELSE None]]
        /\ UNCHANGED <<inside, gen, count, truth>>
\* It ends, and an older build runs the session a while: it reads its own word alone, and writes it.
Older(x) == /\ Len(Reads) < MaxLen
            /\ inside' = Append(Inside, x) /\ truth' = Append(truth, x)
            /\ mem' = Append(Reads, x) /\ same' = Len(Log) /\ known' = (gen # 0) /\ phase' = "idle" /\ at' = 0
            /\ ent' = [g \in Gens |-> [k \in 1..MaxLen |-> IF g = gen /\ k <= count THEN ent[g][k] ELSE None]]
            /\ UNCHANGED <<gen, count>>

Next == \/ \E x \in Items : Push(x) \/ Older(x) \/ \E k \in 1..MaxLen : Insert(k, x) \/ Edit(k, x)
        \/ \E n \in 0..MaxLen : Cut(n)
        \/ Fresh \/ Commit \/ Begin \/ Piece \/ Name \/ Tidy \/ Open
Spec == Init /\ [][Next]_vars

TypeOK == /\ gen \in 0..MaxGen /\ count \in 0..MaxLen /\ Len(mem) <= MaxLen /\ same \in 0..Len(mem) /\ at \in 0..MaxLen
          /\ phase \in {"idle", "whole", "tidy"} /\ known \in BOOLEAN
\* Cut anywhere, the store has the last transcript committed, whole: no entry lost, none of another.
Whole == Reads = truth
\* What the manager takes for the store's is.
SameIsStored == known => \A k \in 1..same : k <= count /\ mem[k] = ent[gen][k]
=============================================================================
