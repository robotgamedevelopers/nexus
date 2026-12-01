--------------------------- MODULE BusBodyStaging ---------------------------
\* The body of a bus delivery as the server decodes it (src/server/bus_frame.h) and puts it in place
\* (src/server/bus_attachment.h), at the layout's arithmetic. The body comes a chunk at a time. While it fits
\* Inline it is held in memory; once it would not, it is staged to a private file, and memory holds only a
\* buffer, written each time it holds Buffer bytes, and at the end. A delivery may be cut at any point before it is
\* acknowledged (the hook's end, its 8 s deadline, a full disk): the message stays on the bus and comes again whole.
\* Once ended, the body is put in place (the AI's attachment, the filtered envelope, or inline), and only a body put
\* in place whole is acknowledged.
\*
\*   MemBounded   memory never holds more than Inline bytes of a body, or Buffer once staged, whatever its size
\*   NeverPartial what is put in place is the whole body, never a cut one's part
\*   AckedWhole   an acknowledged message was put in place whole
\*   Delivered    every message is acknowledged in the end, whatever its size: none is refused for it
\*                (owner, 2026-11-30: no message is ever refused for how big it is)
\*
\* Reversed witnesses (models/witnesses): WBusStageNoSpill (the whole body held in memory, as until 2026-11-30)
\* breaks MemBounded; WBusStageCap (a body over a cap refused, as the 32 MiB limit did) breaks Delivered;
\* WBusStagePartial (a cut delivery's staged part put in place) breaks NeverPartial.
\* tests/model/bus_body_walk.cpp binds the code to it (BusBodyStagingTrace.tla).
EXTENDS Integers

CONSTANTS Inline,   \* bytes held in memory before a body is staged (kBusInlineBytes)
          Buffer,   \* the staged body's write buffer (kBusStageBuffer), at least Inline
          Bodies,   \* the body lengths a message may have
          MaxChunk, \* the most body bytes one chunk decodes to
          MaxCuts   \* how many times a delivery is cut before it is let through

ASSUME Inline \in Nat /\ Buffer \in Nat \ {0} /\ Inline <= Buffer /\ Bodies \subseteq Nat /\ MaxChunk \in Nat \ {0}

None == -1

VARIABLES n,         \* this message's body length
          held,      \* body bytes in memory: the body while it is not staged, else the buffer
          written,   \* body bytes written to the staged file
          spilled,   \* whether the body is staged
          ended,     \* the delivery's line has ended: the body is whole
          placed,    \* the length of the body put in place, or None
          acked,     \* acknowledged on the bus
          cuts       \* cuts of this message so far
vars == <<n, held, written, spilled, ended, placed, acked, cuts>>

Fed == held + written

TypeOK == /\ n \in Bodies /\ held \in Nat /\ written \in Nat /\ spilled \in BOOLEAN /\ ended \in BOOLEAN
          /\ placed \in Nat \cup {None} /\ acked \in BOOLEAN /\ cuts \in Nat

Fresh(len) == /\ n = len /\ held = 0 /\ written = 0 /\ spilled = FALSE /\ ended = FALSE
              /\ placed = None /\ acked = FALSE /\ cuts = 0
Init == \E len \in Bodies : Fresh(len)

\* k more body bytes decoded. Staged, the buffer is written each time it fills, so the file holds whole buffers.
FeedAs(k, spill) ==
    LET total == Fed + k IN
    /\ ~ended
    /\ total <= n
    /\ IF ~spilled /\ (total <= Inline \/ ~spill)
          THEN /\ held' = total /\ UNCHANGED <<written, spilled>>
          ELSE /\ spilled' = TRUE
               /\ written' = (total \div Buffer) * Buffer
               /\ held' = total % Buffer
    /\ UNCHANGED <<n, ended, placed, acked, cuts>>
Feed(k) == FeedAs(k, TRUE)

\* The line's end: a staged body's buffer is written, and the file is the whole body.
End == /\ ~ended
       /\ Fed = n
       /\ ended' = TRUE
       /\ IF spilled THEN /\ written' = written + held /\ held' = 0 ELSE UNCHANGED <<written, held>>
       /\ UNCHANGED <<n, spilled, placed, acked, cuts>>

\* Cut before it is acknowledged: what was decoded is dropped (the staged file with it); the message comes again.
Cut == /\ ~acked
       /\ cuts < MaxCuts
       /\ cuts' = cuts + 1
       /\ held' = 0 /\ written' = 0 /\ spilled' = FALSE /\ ended' = FALSE
       /\ UNCHANGED <<n, placed, acked>>

\* Put in place from the ended delivery: the staged file copied, or the body in memory. Again for a replay, the same.
Place == /\ ended
         /\ placed' = IF spilled THEN written ELSE held
         /\ UNCHANGED <<n, held, written, spilled, ended, acked, cuts>>

Ack == /\ ended /\ placed = n /\ ~acked
       /\ acked' = TRUE
       /\ UNCHANGED <<n, held, written, spilled, ended, placed, cuts>>

\* The next message, once this one is acknowledged.
Next1(len) == /\ acked
              /\ n' = len /\ held' = 0 /\ written' = 0 /\ spilled' = FALSE /\ ended' = FALSE
              /\ placed' = None /\ acked' = FALSE /\ cuts' = 0

Progress == (\E k \in 1..MaxChunk : Feed(k)) \/ End \/ Place \/ Ack
Next == Progress \/ Cut \/ \E len \in Bodies : Next1(len)
Spec == Init /\ [][Next]_vars /\ WF_vars(Progress)

MemBounded == held <= IF spilled THEN Buffer ELSE Inline
NeverPartial == placed \in {None, n}
AckedWhole == acked => placed = n
Delivered == ~acked ~> acked
=============================================================================
