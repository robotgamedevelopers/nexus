------------------------------- MODULE Tables -------------------------------
(***************************************************************************)
(* The server's tables (src/store/tables.h): steps that each change the    *)
(* documents and may append a log entry, one journal record per step, each *)
(* step an operation applied at most once; the log's entries moved into    *)
(* segment files before the snapshot that drops their records; open, after *)
(* any crash, rebuilding the state and the log.                            *)
(*                                                                         *)
(* One level above Journal.tla: a journal record is durable once synced,   *)
(* and a crash keeps either every record written since the last sync or    *)
(* none of them (the torn tail in between is Journal.tla's, which proves   *)
(* the journal keeps a prefix). A step is its number i in 1..N; its        *)
(* changes are a function of i, so the state is the sequence of steps      *)
(* applied, and its log entry, when i is in Logged, is numbered i.         *)
(*                                                                         *)
(* A commit either succeeds whole (the record synced, the step applied and *)
(* acknowledged, and a compaction run or not) or fails at one of the       *)
(* places the code can fail, leaving what that place leaves on disk; then  *)
(* the machine crashes, keeping the volatile writes or not, and open runs. *)
(* The caller sends a step not acknowledged again after an open (it lost   *)
(* the reply): the store must refuse it if it was applied.                 *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS N, Logged, MaxCrashes, Fault
\* Fault: "none" (the code), "applytwice", "snapshotfirst", "keepoverlap", "namedfirst"

VARIABLES
    applied,   \* the steps applied in memory, in order (the state)
    pending,   \* log entries in memory waiting for a segment
    segLast,   \* the highest entry in a segment, as open found it or a compaction made it
    logLast,   \* the highest entry in memory
    recs,      \* durable records since the snapshot (step numbers)
    vrecs,     \* records written but not synced
    snap,      \* the durable snapshot: [steps, last] (the steps it stands for, the last log entry it counts)
    segs,      \* durable segments: a set of [first, last, whole]
    vseg,      \* a segment named but its name not yet durable (or <<>>)
    acked,     \* the steps acknowledged to the caller
    up,        \* open, and not failed
    crashes,
    broken     \* open found a disk it had to refuse

vars == <<applied, pending, segLast, logLast, recs, vrecs, snap, segs, vseg, acked, up, crashes, broken>>

Steps == 1..N
Entries(s) == SelectSeq(s, LAMBDA i : i \in Logged)
Max(S) == IF S = {} THEN 0 ELSE CHOOSE m \in S : \A x \in S : x <= m
Range(seg) == IF seg.whole THEN {e \in Logged : seg.first <= e /\ e <= seg.last} ELSE {}
Sorted(S) == LET n == Cardinality(S) IN [k \in 1..n |-> CHOOSE x \in S : Cardinality({y \in S : y < x}) = k - 1]
InSegs(ss) == UNION {Range(g) : g \in ss}

\* The next step the caller sends: the first not acknowledged.
Next == CHOOSE i \in Steps \cup {N + 1} : i \notin acked /\ \A j \in Steps : j < i => j \in acked

Init == /\ applied = <<>> /\ pending = <<>> /\ segLast = 0 /\ logLast = 0
        /\ recs = <<>> /\ vrecs = <<>> /\ snap = [steps |-> <<>>, last |-> 0]
        /\ segs = {} /\ vseg = <<>> /\ acked = {} /\ up = TRUE /\ crashes = 0 /\ broken = FALSE

Applied(i) == \E k \in 1..Len(applied) : applied[k] = i
\* The store's refusal: the operation applied already (unless the fault), or its entry not above the last.
Refused(i) == \/ (Fault # "applytwice" /\ Applied(i))
              \/ (i \in Logged /\ i <= logLast)
AfterApply(i) == [a |-> Append(applied, i),
                  p |-> IF i \in Logged THEN Append(pending, i) ELSE pending,
                  ll |-> IF i \in Logged THEN i ELSE logLast]

\* The caller is told a refused step's receipt: it was applied, so it is acknowledged now.
Refuse == /\ up /\ Next <= N /\ Refused(Next)
          /\ acked' = acked \cup (IF Applied(Next) THEN {Next} ELSE {})
          /\ UNCHANGED <<applied, pending, segLast, logLast, recs, vrecs, snap, segs, vseg, up, crashes, broken>>

\* A whole commit: synced, applied, acknowledged; with or without the compaction after it.
SegmentOf(p) == [first |-> Head(p), last |-> p[Len(p)], whole |-> TRUE]
CompactNow(p, a, ll, sl) ==
    /\ segs' = IF p = <<>> THEN segs ELSE segs \cup {SegmentOf(p)}
    /\ segLast' = IF p = <<>> THEN sl ELSE p[Len(p)]
    /\ snap' = [steps |-> a, last |-> ll]
    /\ recs' = <<>>
Commit == /\ up /\ Next <= N /\ ~Refused(Next)
          /\ LET n == AfterApply(Next) IN
             /\ applied' = n.a /\ logLast' = n.ll
             /\ acked' = acked \cup {Next}
             /\ vrecs' = <<>>
             /\ \/ /\ recs' = recs \o <<Next>> /\ pending' = n.p
                   /\ UNCHANGED <<snap, segs, segLast>>
                \/ /\ CompactNow(n.p, n.a, n.ll, segLast)
                   /\ pending' = <<>>
          /\ UNCHANGED <<vseg, up, crashes, broken>>

\* A commit that fails, at each place the code can, leaving the store failed (it refuses everything until open).
\*   written:  the record written, the sync failed (volatile)
\*   synced:   the record durable, the compaction after it failed before its segment was named
\*   named:    ... the segment named, its name not yet durable
\*   segment:  ... the segment durable, the snapshot not written
\*   snapped:  ... the snapshot written (a failure after: the log reopened)
\* With "snapshotfirst" the snapshot comes before the segment; with "namedfirst" the segment's name comes before
\* its bytes are durable, so a crash may keep the name with none of them.
FailWritten == /\ up /\ Next <= N /\ ~Refused(Next)
               /\ vrecs' = vrecs \o <<Next>> /\ up' = FALSE
               /\ UNCHANGED <<applied, pending, segLast, logLast, recs, snap, segs, vseg, acked, crashes, broken>>
FailCompact(where) ==
    /\ up /\ Next <= N /\ ~Refused(Next)
    /\ LET a == AfterApply(Next).a
           p == AfterApply(Next).p
           ll == AfterApply(Next).ll
           r == recs \o <<Next>>
           g == IF p = <<>> THEN <<>> ELSE SegmentOf(p)
           snapAfter == [steps |-> a, last |-> ll]
       IN /\ vrecs' = <<>> /\ up' = FALSE
          /\ IF Fault = "snapshotfirst"
                THEN CASE where = "synced" -> /\ recs' = r /\ UNCHANGED <<snap, segs, vseg>>
                       [] where = "snapped" -> /\ snap' = snapAfter /\ recs' = <<>> /\ UNCHANGED <<segs, vseg>>
                       [] where = "named" -> /\ snap' = snapAfter /\ recs' = <<>> /\ vseg' = g /\ UNCHANGED segs
                       [] OTHER -> FALSE
             ELSE CASE where = "synced" -> /\ recs' = r /\ UNCHANGED <<snap, segs, vseg>>
                    [] where = "named" -> /\ recs' = r /\ UNCHANGED snap
                                         /\ IF Fault = "namedfirst" /\ g # <<>>
                                               THEN /\ segs' = segs \cup {[g EXCEPT !.whole = FALSE]} /\ vseg' = <<>>
                                               ELSE /\ vseg' = g /\ UNCHANGED segs
                    [] where = "segment" -> /\ recs' = r /\ UNCHANGED <<snap, vseg>>
                                           /\ segs' = IF g = <<>> THEN segs ELSE segs \cup {g}
                    [] where = "snapped" -> /\ recs' = <<>> /\ snap' = snapAfter /\ UNCHANGED vseg
                                           /\ segs' = IF g = <<>> THEN segs ELSE segs \cup {g}
          /\ UNCHANGED <<applied, pending, segLast, logLast, acked, crashes, broken>>
Places == {"synced", "named", "segment", "snapped"}

\* The machine stops: what was volatile survives (keep) or not; memory is lost; then open (Open) runs.
Crash(keep) == /\ crashes < MaxCrashes
               /\ recs' = IF keep THEN recs \o vrecs ELSE recs
               /\ segs' = IF keep /\ vseg # <<>> THEN segs \cup {vseg} ELSE segs
               /\ vrecs' = <<>> /\ vseg' = <<>>
               /\ crashes' = crashes + 1
               \* Open: the segments by name, the snapshot (refused when it counts entries no segment holds), the records
               \* replayed, keeping only entries past the last segment's end (all of them with "keepoverlap").
               /\ LET sl == Max({g.last : g \in segs'})
                      st == snap.steps \o recs'
                      keepE == IF Fault = "keepoverlap" THEN Entries(recs') ELSE SelectSeq(Entries(recs'), LAMBDA e : e > sl)
                  IN /\ broken' = (snap.last > sl)
                     /\ up' = ~broken'
                     /\ applied' = st
                     /\ segLast' = sl
                     /\ pending' = keepE
                     /\ logLast' = Max({sl, snap.last} \cup {Entries(st)[k] : k \in 1..Len(Entries(st))})
               /\ UNCHANGED <<snap, acked>>

\* What read_log returns: every whole segment's entries in order, then the entries waiting.
ReadLog == LET inSegs == InSegs(segs)
           IN Sorted(inSegs) \o pending

Done == /\ up /\ Next = N + 1 /\ UNCHANGED vars

NextStep == \/ Commit \/ Refuse \/ FailWritten \/ \E w \in Places : FailCompact(w)
            \/ \E k \in BOOLEAN : Crash(k)
            \/ Done

Spec == Init /\ [][NextStep]_vars

TypeOK == /\ applied \in Seq(Steps) /\ pending \in Seq(Logged) /\ up \in BOOLEAN /\ broken \in BOOLEAN
          /\ acked \subseteq Steps /\ crashes \in 0..MaxCrashes

\* No crash leaves a disk open must refuse.
NotBroken == ~broken
\* Every step acknowledged is in the state once the store is open.
NoAckedLost == up => \A i \in acked : Applied(i)
\* No operation is applied twice.
AppliedOnce == \A j, k \in 1..Len(applied) : j # k => applied[j] # applied[k]
\* The log reads every applied step's entry exactly once, in order, and nothing else.
LogExactlyOnce == up => ReadLog = Entries(applied)
\* The state is a prefix of the run.
StatePrefix == \A k \in 1..Len(applied) : applied[k] = k \/ Fault = "applytwice"
=============================================================================
