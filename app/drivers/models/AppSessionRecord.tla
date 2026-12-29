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
                      \* one is erased before the log names the new; "mark": a changed entry is taken for the store's;
                      \* "reuse": a whole transcript goes into the generation after the log's, tried before or not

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
    top,        \* the highest generation ever tried
    aside,      \* a session set aside as corrupt: its generation, its count and what it said; <<>> for none
    truth       \* the last transcript committed

vars == <<inside, gen, count, ent, mem, same, known, phase, at, top, aside, truth>>

Gens == 1..MaxGen
Min(a, b) == IF a < b THEN a ELSE b
Absent == <<None>>
Log == IF gen = 0 THEN <<>> ELSE [k \in 1..count |-> ent[gen][k]]
Inside == IF inside = Absent THEN <<>> ELSE inside
\* What a server that opens the store finds.
Reads == Log \o Inside

\* The highest generation the store shows a try of: what a server that opens it goes on from (SessionRecords::look).
Tried == LET g == {0, gen} \cup (IF aside = <<>> THEN {} ELSE {aside[1]}) \cup {h \in Gens : \E k \in 1..MaxLen : ent[h][k] # None}
         IN CHOOSE h \in g : \A o \in g : o <= h

Init == /\ inside \in {Absent} \cup UNION {[1..n -> Items] : n \in 0..MaxLen}      \* new, or an older build's store
        /\ gen = 0 /\ count = 0 /\ ent = [g \in Gens |-> [k \in 1..MaxLen |-> None]]
        /\ mem = Inside /\ same = 0 /\ known = FALSE /\ phase = "idle" /\ at = 0 /\ top = 0 /\ aside = <<>>
        /\ truth = Inside

Change(new, from) == /\ phase = "idle" /\ Len(new) <= MaxLen /\ mem' = new
                     /\ same' = IF Fault = "mark" THEN Min(same, Len(new)) ELSE Min(same, from)
                     /\ UNCHANGED <<inside, gen, count, ent, known, phase, at, top, aside, truth>>
Push(x) == Change(Append(mem, x), Len(mem))
Insert(k, x) == k \in 1..Len(mem) /\ Change(SubSeq(mem, 1, k - 1) \o <<x>> \o SubSeq(mem, k, Len(mem)), k - 1)
Edit(k, x) == k \in 1..Len(mem) /\ mem[k] # x /\ Change([mem EXCEPT ![k] = x], k - 1)
Cut(n) == n < Len(mem) /\ Change(SubSeq(mem, 1, n), n)
\* A fresh conversation under the same id: a list the store knows nothing of.
Fresh == /\ phase = "idle" /\ mem' = <<>> /\ same' = 0 /\ known' = FALSE
         /\ UNCHANGED <<inside, gen, count, ent, phase, at, top, aside, truth>>

Kept == inside' = Absent /\ truth' = mem /\ same' = Len(mem) /\ known' = TRUE

Commit == /\ phase = "idle" /\ known
          /\ ent' = [ent EXCEPT ![gen] = [k \in 1..MaxLen |->
                        IF k <= same THEN @[k] ELSE IF k <= Len(mem) THEN mem[k] ELSE IF k <= count THEN None ELSE @[k]]]
          /\ count' = Len(mem) /\ Kept /\ UNCHANGED <<gen, mem, phase, at, top, aside>>

Next1 == IF Fault = "inplace" /\ gen # 0 THEN gen ELSE top
\* Of a transcript the store does not hold, or of one that changed by more than a piece.
Begin == /\ phase = "idle" /\ top < MaxGen /\ phase' = "whole" /\ at' = 0
         /\ top' = (IF Fault = "reuse" THEN gen ELSE top) + 1
         /\ IF Fault = "early" THEN gen' = top' /\ count' = Len(mem) ELSE UNCHANGED <<gen, count>>
         /\ ent' = IF Fault = "tidyfirst" /\ gen # 0 THEN [ent EXCEPT ![gen] = [k \in 1..MaxLen |-> None]] ELSE ent
         /\ UNCHANGED <<inside, mem, same, known, aside, truth>>
Target == IF Fault = "early" THEN gen ELSE Next1
Piece == /\ phase = "whole" /\ at < Len(mem) /\ at' = at + 1
         /\ ent' = [ent EXCEPT ![Target][at + 1] = mem[at + 1]]
         /\ UNCHANGED <<inside, gen, count, mem, same, known, phase, top, aside, truth>>
Name == /\ phase = "whole"
        /\ ent' = [ent EXCEPT ![Target] = [k \in 1..MaxLen |-> IF k > at /\ k <= Len(mem) THEN mem[k] ELSE @[k]]]
        /\ gen' = Target /\ count' = Len(mem) /\ Kept
        /\ phase' = (IF gen # 0 /\ gen' # gen THEN "tidy" ELSE "idle")
        /\ at' = gen     \* the generation to erase
        /\ UNCHANGED <<mem, top, aside>>
\* The transaction is refused, or fails, and the server goes on with what it holds in memory.
Refused == /\ phase = "whole" /\ phase' = "idle"
           /\ UNCHANGED <<inside, gen, count, ent, mem, same, known, at, top, aside, truth>>
Tidy == /\ phase = "tidy" /\ phase' = "idle"
        /\ ent' = [ent EXCEPT ![at] = [k \in 1..MaxLen |-> None]]
        /\ UNCHANGED <<inside, gen, count, mem, same, known, at, top, aside, truth>>

\* The server ends, at any moment, and this build opens the store: what is nobody's goes.
Open == /\ mem' = Reads /\ same' = Len(Log) /\ known' = (gen # 0) /\ phase' = "idle" /\ at' = 0
        /\ ent' = [g \in Gens |-> [k \in 1..MaxLen |-> IF (g = gen /\ k <= count) \/ (aside # <<>> /\ g = aside[1] /\ k <= aside[2])
                                                    THEN ent[g][k] ELSE None]]
        /\ top' = Tried /\ UNCHANGED <<inside, gen, count, aside, truth>>
\* It ends, and an older build runs the session a while: it reads its own word alone, and writes it.
Older(x) == /\ Len(Reads) < MaxLen
            /\ inside' = Append(Inside, x) /\ truth' = Append(truth, x)
            /\ mem' = Append(Reads, x) /\ same' = Len(Log) /\ known' = (gen # 0) /\ phase' = "idle" /\ at' = 0
            /\ ent' = [g \in Gens |-> [k \in 1..MaxLen |-> IF (g = gen /\ k <= count) \/ (aside # <<>> /\ g = aside[1] /\ k <= aside[2])
                                                    THEN ent[g][k] ELSE None]]
            /\ top' = Tried /\ UNCHANGED <<gen, count, aside>>

\* A byte of the session is bad: it is set aside with its log, and one made anew under its id has a log of its own.
SetAside == /\ phase = "idle" /\ aside = <<>> /\ gen # 0 /\ inside = Absent
            /\ aside' = <<gen, count, Log>> /\ gen' = 0 /\ count' = 0
            /\ mem' = <<>> /\ same' = 0 /\ known' = FALSE /\ truth' = <<>>
            /\ UNCHANGED <<inside, ent, phase, at, top>>

Next == \/ \E x \in Items : Push(x) \/ Older(x) \/ \E k \in 1..MaxLen : Insert(k, x) \/ Edit(k, x)
        \/ \E n \in 0..MaxLen : Cut(n)
        \/ Fresh \/ Commit \/ Begin \/ Piece \/ Name \/ Refused \/ Tidy \/ Open \/ SetAside
Spec == Init /\ [][Next]_vars

TypeOK == /\ gen \in 0..MaxGen /\ count \in 0..MaxLen /\ Len(mem) <= MaxLen /\ same \in 0..Len(mem) /\ at \in 0..MaxLen + MaxGen /\ top \in 0..MaxGen
          /\ phase \in {"idle", "whole", "tidy"} /\ known \in BOOLEAN
\* Cut anywhere, the store has the last transcript committed, whole: no entry lost, none of another.
Whole == Reads = truth
\* What was set aside is there still, for whoever mends it.
AsideKept == aside # <<>> => [k \in 1..aside[2] |-> ent[aside[1]][k]] = aside[3]
\* What the manager takes for the store's is.
SameIsStored == known => \A k \in 1..same : k <= count /\ mem[k] = ent[gen][k]
=============================================================================
