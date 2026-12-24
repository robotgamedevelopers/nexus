------------------------------ MODULE UiAudioSlots ------------------------------
(***************************************************************************)
(* The UI voice's ring of slots (UiAudio::slots_, app/window_audio/         *)
(* ui_audio.h). A press's cue does not fit one atomic word, so the worker   *)
(* hands the render callback a ticket, and the cue's words wait in slot     *)
(* `ticket % K`. play() writes a slot again K cues later, on the frame's    *)
(* thread, while the render thread may be about to read it for the older    *)
(* ticket, or half way through. So a slot holds its ticket, 0 while it is   *)
(* being written, and the render looks at it before and after it reads the  *)
(* words (UiAudio::start): a slot that is not its ticket's starts nothing.  *)
(*                                                                         *)
(* The arithmetic is the code's: tickets count up from 1, a slot is         *)
(* ticket % K, 0 is no ticket. K is 3 here and kSlots (8) in the code's     *)
(* trace (UiAudioSlotsTrace.tla, tests/ui_audio_walk.cpp).                  *)
(*                                                                         *)
(* Guard = FALSE is the ring without the slot's ticket                      *)
(* (witnesses/WUiAudioSlotsNoGuard.cfg): an old ticket plays a newer cue,   *)
(* which its own ticket then plays again.                                   *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS K, Plays, Guard

VARIABLES
    tickets,    \* the last ticket given (UiAudio::tickets_)
    writing,    \* the ticket whose slot play() is writing, 0 for none
    wrote,      \* whether its words are written
    ticketOf,   \* each slot's ticket
    wordsOf,    \* the ticket whose cue each slot's words are
    queued,     \* the session's waiting cue
    pending,    \* the ticket in the render's hands (UiAudio::pending_)
    reading,    \* the ticket a render is starting, 0 for none
    read,       \* whose words it has read, 0 before
    played,     \* the last ticket started
    content     \* whose words that start played

vars == <<tickets, writing, wrote, ticketOf, wordsOf, queued, pending, reading, read, played, content>>

Slot(t) == t % K

TypeOK ==
    /\ tickets \in 0 .. Plays /\ writing \in 0 .. Plays /\ wrote \in BOOLEAN
    /\ ticketOf \in [0 .. K - 1 -> 0 .. Plays] /\ wordsOf \in [0 .. K - 1 -> 0 .. Plays]
    /\ queued \in 0 .. Plays /\ pending \in 0 .. Plays /\ reading \in 0 .. Plays /\ read \in 0 .. Plays
    /\ played \in 0 .. Plays /\ content \in 0 .. Plays

Init ==
    /\ tickets = 0 /\ writing = 0 /\ wrote = FALSE
    /\ ticketOf = [s \in 0 .. K - 1 |-> 0] /\ wordsOf = [s \in 0 .. K - 1 |-> 0]
    /\ queued = 0 /\ pending = 0 /\ reading = 0 /\ read = 0 /\ played = 0 /\ content = 0

\* play(), three writes: the slot is nobody's, its words, its ticket (and the ticket is asked for). The worker's turns
\* wait for play()'s lock; the render does not.
PlayBegin ==
    /\ writing = 0 /\ tickets < Plays
    /\ tickets' = tickets + 1 /\ writing' = tickets + 1 /\ wrote' = FALSE
    /\ ticketOf' = [ticketOf EXCEPT ![Slot(tickets + 1)] = 0]
    /\ UNCHANGED <<wordsOf, queued, pending, reading, read, played, content>>
PlayWords ==
    /\ writing # 0 /\ ~wrote
    /\ wrote' = TRUE /\ wordsOf' = [wordsOf EXCEPT ![Slot(writing)] = writing]
    /\ UNCHANGED <<tickets, writing, ticketOf, queued, pending, reading, read, played, content>>
PlayEnd ==
    /\ writing # 0 /\ wrote
    /\ ticketOf' = [ticketOf EXCEPT ![Slot(writing)] = writing]
    /\ queued' = writing /\ writing' = 0 /\ wrote' = FALSE
    /\ UNCHANGED <<tickets, wordsOf, pending, reading, read, played, content>>

\* The worker hands the waiting ticket to the render (handOver): it replaces one not yet taken.
HandOver ==
    /\ writing = 0 /\ queued # 0
    /\ pending' = queued /\ queued' = 0
    /\ UNCHANGED <<tickets, writing, wrote, ticketOf, wordsOf, reading, read, played, content>>

\* The worker takes back what a lost output never took (takeBack, closed): the newest goes to the next output.
TakeBack ==
    /\ writing = 0 /\ pending # 0 /\ reading = 0
    /\ queued' = (IF queued # 0 THEN queued ELSE pending) /\ pending' = 0
    /\ UNCHANGED <<tickets, writing, wrote, ticketOf, wordsOf, reading, read, played, content>>

\* A render takes the ticket in hand, looks at its slot, reads the words, looks again, and starts what it read.
RenderTake ==
    /\ reading = 0 /\ pending # 0
    /\ reading' = pending /\ pending' = 0 /\ read' = 0
    /\ UNCHANGED <<tickets, writing, wrote, ticketOf, wordsOf, queued, played, content>>
Mine == ~Guard \/ ticketOf[Slot(reading)] = reading
RenderRead ==
    /\ reading # 0 /\ read = 0 /\ Mine /\ wordsOf[Slot(reading)] # 0
    /\ read' = wordsOf[Slot(reading)]
    /\ UNCHANGED <<tickets, writing, wrote, ticketOf, wordsOf, queued, pending, reading, played, content>>
RenderStart ==
    /\ reading # 0 /\ read # 0 /\ Mine
    /\ played' = reading /\ content' = read /\ reading' = 0 /\ read' = 0
    /\ UNCHANGED <<tickets, writing, wrote, ticketOf, wordsOf, queued, pending>>
RenderSkip ==
    /\ reading # 0 /\ ~Mine
    /\ reading' = 0 /\ read' = 0
    /\ UNCHANGED <<tickets, writing, wrote, ticketOf, wordsOf, queued, pending, played, content>>

Rest == tickets = Plays /\ writing = 0 /\ queued = 0 /\ pending = 0 /\ reading = 0 /\ UNCHANGED vars

Next == PlayBegin \/ PlayWords \/ PlayEnd \/ HandOver \/ TakeBack \/ RenderTake \/ RenderRead \/ RenderStart
        \/ RenderSkip \/ Rest

Spec == Init /\ [][Next]_vars

---------------------------------------------------------------------------
\* A started ticket plays its own cue.
OwnCue == played = content
\* The newest cue is never lost: once nothing is on its way, the last cue asked for is the last that played.
NewestPlays == (writing = 0 /\ queued = 0 /\ pending = 0 /\ reading = 0) => played = tickets
\* No cue starts after a newer one, and none twice.
OnlyNewer == [][played' # played => played' > played]_played
=============================================================================
