------------------------ MODULE AppDeferredPerson ------------------------
\* One accepted person's prompt while Claude finishes its own turn, Muse
\* changes model, or a Grok/Antigravity setting waits for its answer. A
\* later queued prompt distinguishes prepend from append.
\* Each transition changing disk is one successful checkpoint. A refusal
\* can stutter or lose power before the checkpoint. Retry and crash cycles
\* are unbounded in time but reuse the same finite states.
EXTENDS Naturals, Sequences

CONSTANT Fault
ASSUME Fault \in {"none", "forget", "speculate"}

VARIABLES phase, disk, shown, owner, down
vars == <<phase, disk, shown, owner, down>>

First == [text |-> "original", shown |-> TRUE]
Later == [text |-> "later", shown |-> FALSE]
Empty == [marker |-> <<>>, q |-> <<Later>>]
Hold(entry, rest) == [marker |-> IF Fault = "forget" THEN <<>> ELSE <<entry>>, q |-> rest]
Queued == [Empty EXCEPT !.q = <<First>> \o @]
Stopped == [Empty EXCEPT !.q = <<>>]

\* Original transcript entry and proof of deferral commit with the open.
Init == /\ phase = "waiting" /\ disk = Hold(First, <<Later>>) /\ shown = 1
        /\ owner \in {"claude", "muse", "acp"} /\ down = FALSE

\* The successor has the live continuation. A pending Muse model request
\* or ACP setting prevents detach while the opener waits. Refused adoption
\* follows ColdOpen instead.
Adopt == /\ phase = "waiting" /\ owner = "claude"
         /\ owner' = "adopted"
         /\ UNCHANGED <<phase, disk, shown, down>>

\* Persist intent before the frame can cross into the driver. A crash from
\* this point cannot establish that the driver received zero bytes.
Intent == /\ phase = "waiting"
          /\ phase' = "intent" /\ disk' = Empty
          /\ UNCHANGED <<shown, owner, down>>

Write == /\ phase = "intent"
         /\ phase' \in {"sent", "uncertain", "refused"}
         /\ UNCHANGED <<disk, shown, owner, down>>

\* A driver that exits before write, or explicitly rejects every byte,
\* returns the original entry at the front. A failed reset checkpoint
\* leaves "refused" with only the prior intent durable.
Reset == /\ phase \in {"waiting", "refused"}
         /\ phase' = "queued" /\ disk' = Queued
         /\ UNCHANGED <<shown, owner, down>>

\* The ACP setting's answer never comes: its 45 s limit fails the unbegun
\* turn and owes recovery on the marked-down driver, with the never-written
\* prompt back at the front. Only the durable marker can come back: a wait
\* that never checkpointed has nothing to return.
Timeout == /\ phase = "waiting" /\ owner = "acp" /\ disk.marker = <<First>>
           /\ phase' = "queued" /\ disk' = Queued /\ down' = TRUE
           /\ UNCHANGED <<shown, owner>>

Stop == /\ phase \in {"waiting", "queued", "refused"}
        /\ phase' = "stopped" /\ disk' = Stopped /\ down' = FALSE
        /\ UNCHANGED <<shown, owner>>

\* Phase tracks what was owed independently of what the disk retained.
\* On a cold open the only positive evidence is the stored marker.
ColdOpen ==
    /\ phase' = CASE phase = "waiting" -> "queued"
                   [] phase \in {"intent", "refused"} -> "uncertain"
                   [] OTHER -> phase
    /\ disk' = IF Fault = "speculate" /\ phase \in {"intent", "uncertain", "sent"}
               THEN Queued
               ELSE [disk EXCEPT !.marker = <<>>, !.q = disk.marker \o @]
    /\ UNCHANGED <<shown, owner, down>>

\* Recovery runs the queue on a fresh driver: the mark goes down with it.
Retry == /\ phase = "queued" /\ disk.q # <<>>
         /\ phase' = "waiting"
         /\ shown' = IF Head(disk.q).shown THEN shown ELSE shown + 1
         /\ disk' = Hold(Head(disk.q), Tail(disk.q))
         /\ down' = FALSE
         /\ UNCHANGED owner

Next == Adopt \/ Intent \/ Write \/ Reset \/ Timeout \/ Stop \/ ColdOpen \/ Retry
Spec == Init /\ [][Next]_vars

\* One exact, already displayed copy ahead of the later prompt, even after
\* a second cold open. Neither a stop nor an ambiguous write revives it.
OnceAtFront == phase = "queued" => disk = Queued
NoSpeculativeReplay == phase \in {"intent", "uncertain", "sent", "refused"} => disk = Empty
StopClears == phase = "stopped" => disk = Stopped
ShownOnce == shown = 1
DeferredProof == phase = "waiting" => disk = [Empty EXCEPT !.marker = <<First>>]
\* A marked-down driver only ever waits with the prompt queued for it.
DownQueued == down => phase = "queued"
DownNeedsFront == down => disk = Queued
=============================================================================
