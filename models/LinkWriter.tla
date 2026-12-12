---------------------------- MODULE LinkWriter -----------------------------
\* A window on a durable-ack link. Link checks the effects on the transcript
\* at the durable boundary. Here we split delivery from flushing, including a
\* crash that leaves only a prefix of a batch. LoopPass checks the ordering
\* of driver effects. No subsequent batch is applied until the writer returns.
EXTENDS Integers, Sequences, LinkRange

CONSTANT Limit
VARIABLES issued, applied, disk, writing, transport, retained, done
vars == <<issued, applied, disk, writing, transport, retained, done>>

Numbers(lo, hi) == [i \in 1..(hi - lo + 1) |-> lo + i - 1]
Init ==
    /\ issued = 0 /\ applied = 0 /\ disk = 0 /\ writing = FALSE
    /\ transport = 0 /\ retained = <<>> /\ done = <<>>

Issue ==
    /\ issued < Limit
    /\ issued' = issued + 1
    /\ retained' = Append(retained, issued')
    /\ UNCHANGED <<applied, disk, writing, transport, done>>

Deliver(first, last) ==
    /\ ~writing /\ first \in 1..issued /\ last \in first..issued
    /\ IF AcceptRange(applied, first, last)
       THEN /\ applied' = last
            /\ done' = done \o Numbers(applied + 1, last)
       ELSE UNCHANGED <<applied, done>>
    /\ UNCHANGED <<issued, disk, writing, transport, retained>>

Submit ==
    /\ ~writing /\ applied > disk
    /\ writing' = TRUE
    /\ UNCHANGED <<issued, applied, disk, transport, retained, done>>

\* A successful completion is the sole live advance of the durable counter.
Complete ==
    /\ writing /\ disk' = applied /\ writing' = FALSE
    /\ UNCHANGED <<issued, applied, transport, retained, done>>

\* On failure the loop stops. Reopen at any intact prefix. A reconnect
\* starts its transport at the first action still held by the window.
Recover(kept) ==
    /\ kept \in disk..(IF writing THEN applied ELSE disk)
    /\ disk' = kept /\ applied' = kept /\ writing' = FALSE
    /\ done' = SubSeq(done, 1, kept)
    /\ transport' = issued - Len(retained)
    /\ UNCHANGED <<issued, retained>>

Trim(n) == SubSeq(retained, 1 + (n - (issued - Len(retained))), Len(retained))

\* mosh can discard its copy while the window still needs its own copy.
AckWith(drop) ==
    /\ transport < applied /\ transport' = applied
    /\ retained' = IF drop THEN Trim(applied) ELSE retained
    /\ UNCHANGED <<issued, applied, disk, writing, done>>

\* Sessions.nextAction is exclusive. Zero means unknown. Earlier states
\* may be delayed. A counter beyond the issued stream is ignored.
Observe(next) ==
    /\ next \in 0..(disk + 1) \cup {issued + 2}
    /\ retained' = IF next > issued - Len(retained) + 1 /\ next <= issued + 1
                   THEN Trim(next - 1) ELSE retained
    /\ UNCHANGED <<issued, applied, disk, writing, transport, done>>

NextWith(drop) ==
    \/ Issue
    \/ \E first, last \in 1..issued : Deliver(first, last)
    \/ Submit \/ Complete
    \/ \E kept \in disk..applied : Recover(kept)
    \/ AckWith(drop)
    \/ \E next \in 0..(disk + 1) \cup {issued + 2} : Observe(next)

Spec == Init /\ [][NextWith(FALSE)]_vars
TrimOnTransport == Init /\ [][NextWith(TRUE)]_vars

TypeOK ==
    /\ issued \in 0..Limit /\ applied \in 0..issued /\ disk \in 0..applied
    /\ writing \in BOOLEAN /\ transport \in 0..applied

ExactlyOnce == done = Numbers(1, applied)
CanReplay ==
    /\ issued - Len(retained) <= disk
    /\ retained = Numbers(issued - Len(retained) + 1, issued)
=============================================================================
