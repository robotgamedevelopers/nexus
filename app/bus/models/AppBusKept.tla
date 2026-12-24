----------------------------- MODULE AppBusKept -----------------------------
(* The bus's records in memory (app/bus/records.h; BusEngine::mutate, cache_ in app/bus/bus.cpp): shared until
   changed. A list of records is a table from key to object; copying a list copies the table, not the objects. An
   operation works on a copy of the kept list, commits what it changed, and then its copy is the kept one; a refused
   commit drops the copy and the kept list, which is read from the store again. A reader (snapshot()) holds a copy of its
   own meanwhile. Another writer of the store moves its version, and the kept list is used only at the store's version.

     heap   the objects: heap[p] is a record's value
     store  [ver, recs]; None where there is no record
     kept   [on, ver, rows]   the bus's list (rows: key -> object, 0 for none)
     work   [on, ver, rows]   the operation's copy
     read   [on, rows, saw]   a reader's copy and what it saw when it took it

   Keys are numbers. The list itself is shared too, and the commit skips the records at its head and tail that are the
   same objects (delta_records): both only save work, and are left out. A state with records set aside is never kept.

   Invariants:
     KeptIsStore   the kept list, where it may be used, reads as the store
     ReadersKeep   a reader's copy never changes
   Reversed witnesses (witnesses/WAppBusKept*.cfg), each refused by the property named:
     inplace   a shared record is edited where it is                             ReadersKeep
     missed    the same, found in the commit: an edited object is the same       KeptIsStore
               object, so comparing addresses does not find the change
     keepwork  a refused commit keeps the operation's copy                       KeptIsStore
     blind     the kept list is used at any version of the store                 KeptIsStore *)
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS Keys, Vals, MaxHeap, MaxVer, Bug
None == "-"

VARIABLES heap, store, kept, work, read
vars == <<heap, store, kept, work, read>>

NoRows == [k \in Keys |-> 0]
Off == [on |-> FALSE, ver |-> 0, rows |-> NoRows]
Value(rows, k) == IF rows[k] = 0 THEN None ELSE heap[rows[k]]
Reads(rows) == [k \in Keys |-> Value(rows, k)]

Init ==
    /\ heap = <<>>
    /\ store = [ver |-> 1, recs |-> [k \in Keys |-> None]]
    /\ kept = Off /\ work = Off
    /\ read = [on |-> FALSE, rows |-> NoRows, saw |-> [k \in Keys |-> None]]

Usable == kept.on /\ (kept.ver = store.ver \/ Bug = "blind")

\* The store is read whole: an object for each record.
Load ==
    /\ ~Usable /\ ~work.on
    /\ LET here == {k \in Keys : store.recs[k] # None}
           order == [k \in here |-> Cardinality({j \in here : j <= k})] IN
       /\ Len(heap) + Cardinality(here) <= MaxHeap
       /\ heap' = heap \o [i \in 1..Cardinality(here) |-> store.recs[CHOOSE k \in here : order[k] = i]]
       /\ kept' = [on |-> TRUE, ver |-> store.ver,
                   rows |-> [k \in Keys |-> IF k \in here THEN Len(heap) + order[k] ELSE 0]]
    /\ UNCHANGED <<store, work, read>>

Begin == Usable /\ ~work.on /\ work' = [kept EXCEPT !.on = TRUE] /\ UNCHANGED <<heap, store, kept, read>>

\* Held by another list too: the kept one, or a reader's.
Shared(p) == \E k \in Keys : (kept.on /\ kept.rows[k] = p) \/ (read.on /\ read.rows[k] = p)
Write(k, v) ==
    /\ work.on /\ Value(work.rows, k) # v
    /\ IF work.rows[k] # 0 /\ (~Shared(work.rows[k]) \/ Bug \in {"inplace", "missed"})
       THEN heap' = [heap EXCEPT ![work.rows[k]] = v] /\ UNCHANGED work
       ELSE /\ Len(heap) < MaxHeap
            /\ heap' = Append(heap, v)
            /\ work' = [work EXCEPT !.rows[k] = Len(heap) + 1]
    /\ UNCHANGED <<store, kept, read>>
Erase(k) ==
    /\ work.on /\ work.rows[k] # 0
    /\ work' = [work EXCEPT !.rows[k] = 0]
    /\ UNCHANGED <<heap, store, kept, read>>

\* What the operation changed: where its object is not the kept one's (delta_records).
Changed == {k \in Keys : work.rows[k] # kept.rows[k]}
Commit ==
    /\ work.on /\ kept.on /\ work.ver = store.ver /\ store.ver < MaxVer
    /\ store' = [ver |-> store.ver + 1,
                 recs |-> [k \in Keys |-> IF k \in Changed THEN Value(work.rows, k) ELSE store.recs[k]]]
    /\ kept' = [work EXCEPT !.ver = store.ver + 1]
    /\ work' = Off
    /\ UNCHANGED <<heap, read>>
\* A conflict with another writer, or a disk error.
Refused ==
    /\ work.on
    /\ kept' = IF Bug = "keepwork" THEN [work EXCEPT !.ver = store.ver] ELSE Off
    /\ work' = Off
    /\ UNCHANGED <<heap, store, read>>

\* Another writer of the store.
Outside(k, v) ==
    /\ store.ver < MaxVer /\ store.recs[k] # v
    /\ store' = [ver |-> store.ver + 1, recs |-> [store.recs EXCEPT ![k] = v]]
    /\ UNCHANGED <<heap, kept, work, read>>

TakeRead == Usable /\ ~work.on /\ read' = [on |-> TRUE, rows |-> kept.rows, saw |-> Reads(kept.rows)] /\ UNCHANGED <<heap, store, kept, work>>
DropRead == read.on /\ read' = [read EXCEPT !.on = FALSE] /\ UNCHANGED <<heap, store, kept, work>>

Next ==
    \/ Load \/ Begin \/ Commit \/ Refused \/ TakeRead \/ DropRead
    \/ \E k \in Keys, v \in Vals : Write(k, v) \/ Outside(k, v)
    \/ \E k \in Keys : Erase(k)
    \/ UNCHANGED vars
Spec == Init /\ [][Next]_vars

KeptIsStore == (Usable /\ ~work.on) => Reads(kept.rows) = store.recs
ReadersKeep == read.on => Reads(read.rows) = read.saw
=============================================================================
