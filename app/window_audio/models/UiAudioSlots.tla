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
(* trace (UiAudioSlotsTrace.tla, tests/ui_audio_walk.cpp). A cue's words    *)
(* are two, written and read one after the other: two are enough to tear.   *)
(*                                                                         *)
(* Fault, for the reversed witnesses:                                       *)
(*   "no-look"    the ring without the slot's ticket: an old ticket plays a *)
(*                newer cue, which its own ticket then plays again          *)
(*   "one-look"   no look after the words are read: half of one cue, half   *)
(*                of another                                                *)
(*   "no-zero"    a slot keeps its old ticket while it is written over: the *)
(*                same                                                      *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS K, Plays, Fault

VARIABLES
    tickets,    \* the last ticket given (UiAudio::tickets_)
    writing,    \* the ticket whose slot play() is writing, 0 for none
    wrote,      \* how many of its two words are written
    ticketOf,   \* each slot's ticket
    first,      \* the ticket whose first word each slot holds
    second,     \* and its second
    queued,     \* the session's waiting cue
    pending,    \* the ticket in the render's hands (UiAudio::pending_)
    reading,    \* the ticket a render is starting, 0 for none
    looked,     \* whether it has looked at the slot, and found its ticket
    readFirst,  \* whose first word it has read, 0 before
    readSecond, \* and second
    played,     \* the last ticket started
    content     \* whose two words that start played

vars == <<tickets, writing, wrote, ticketOf, first, second, queued, pending, reading, looked, readFirst, readSecond,
          played, content>>
ring == <<ticketOf, first, second>>
render == <<reading, looked, readFirst, readSecond, played, content>>

Slot(t) == t % K
Tickets == 0 .. Plays

TypeOK ==
    /\ tickets \in Tickets /\ writing \in Tickets /\ wrote \in 0 .. 2
    /\ ticketOf \in [0 .. K - 1 -> Tickets] /\ first \in [0 .. K - 1 -> Tickets] /\ second \in [0 .. K - 1 -> Tickets]
    /\ queued \in Tickets /\ pending \in Tickets /\ reading \in Tickets /\ readFirst \in Tickets /\ readSecond \in Tickets
    /\ looked \in BOOLEAN /\ played \in Tickets /\ content \in Tickets \X Tickets

Init ==
    /\ tickets = 0 /\ writing = 0 /\ wrote = 0
    /\ ticketOf = [s \in 0 .. K - 1 |-> 0] /\ first = [s \in 0 .. K - 1 |-> 0] /\ second = [s \in 0 .. K - 1 |-> 0]
    /\ queued = 0 /\ pending = 0 /\ reading = 0 /\ looked = FALSE /\ readFirst = 0 /\ readSecond = 0 /\ played = 0 /\ content = <<0, 0>>

\* play(): the slot is nobody's, its words, its ticket (and the ticket is asked for). The worker's turns wait for play()'s
\* lock; the render does not.
PlayBegin ==
    /\ writing = 0 /\ tickets < Plays
    /\ tickets' = tickets + 1 /\ writing' = tickets + 1 /\ wrote' = 0
    /\ ticketOf' = IF Fault = "no-zero" THEN ticketOf ELSE [ticketOf EXCEPT ![Slot(tickets + 1)] = 0]
    /\ UNCHANGED <<first, second, queued, pending>> /\ UNCHANGED render
PlayFirst ==
    /\ writing # 0 /\ wrote = 0
    /\ wrote' = 1 /\ first' = [first EXCEPT ![Slot(writing)] = writing]
    /\ UNCHANGED <<tickets, writing, ticketOf, second, queued, pending>> /\ UNCHANGED render
PlaySecond ==
    /\ writing # 0 /\ wrote = 1
    /\ wrote' = 2 /\ second' = [second EXCEPT ![Slot(writing)] = writing]
    /\ UNCHANGED <<tickets, writing, ticketOf, first, queued, pending>> /\ UNCHANGED render
PlayEnd ==
    /\ writing # 0 /\ wrote = 2
    /\ ticketOf' = [ticketOf EXCEPT ![Slot(writing)] = writing]
    /\ queued' = writing /\ writing' = 0 /\ wrote' = 0
    /\ UNCHANGED <<tickets, first, second, pending>> /\ UNCHANGED render

\* The worker hands the waiting ticket to the render (handOver): it replaces one not yet taken.
HandOver ==
    /\ writing = 0 /\ queued # 0
    /\ pending' = queued /\ queued' = 0
    /\ UNCHANGED <<tickets, writing, wrote>> /\ UNCHANGED ring /\ UNCHANGED render

\* The worker takes back what a lost output never took (takeBack, closed): the newest goes to the next output.
TakeBack ==
    /\ writing = 0 /\ pending # 0 /\ reading = 0
    /\ queued' = (IF queued # 0 THEN queued ELSE pending) /\ pending' = 0
    /\ UNCHANGED <<tickets, writing, wrote>> /\ UNCHANGED ring /\ UNCHANGED render

\* A render takes the ticket in hand, looks at its slot, reads the words, looks again, and starts what it read.
RenderTake ==
    /\ reading = 0 /\ pending # 0
    /\ reading' = pending /\ pending' = 0 /\ looked' = FALSE /\ readFirst' = 0 /\ readSecond' = 0
    /\ UNCHANGED <<tickets, writing, wrote, queued, played, content>> /\ UNCHANGED ring
Mine == ticketOf[Slot(reading)] = reading
RenderLook ==
    /\ reading # 0 /\ ~looked /\ (Mine \/ Fault = "no-look")
    /\ looked' = TRUE
    /\ UNCHANGED <<tickets, writing, wrote, queued, pending, reading, readFirst, readSecond, played, content>>
    /\ UNCHANGED ring
RenderFirst ==
    /\ looked /\ readFirst = 0
    /\ readFirst' = first[Slot(reading)]
    /\ UNCHANGED <<tickets, writing, wrote, queued, pending, reading, looked, readSecond, played, content>>
    /\ UNCHANGED ring
RenderSecond ==
    /\ readFirst # 0 /\ readSecond = 0
    /\ readSecond' = second[Slot(reading)]
    /\ UNCHANGED <<tickets, writing, wrote, queued, pending, reading, looked, readFirst, played, content>>
    /\ UNCHANGED ring
RenderStart ==
    /\ readSecond # 0 /\ (Mine \/ Fault \in {"no-look", "one-look"})
    /\ played' = reading /\ content' = <<readFirst, readSecond>> /\ reading' = 0 /\ looked' = FALSE /\ readFirst' = 0 /\ readSecond' = 0
    /\ UNCHANGED <<tickets, writing, wrote, queued, pending>> /\ UNCHANGED ring
RenderSkip ==
    /\ reading # 0 /\ ~Mine /\ Fault # "no-look"
    /\ ~looked \/ (readSecond # 0 /\ Fault # "one-look")
    /\ reading' = 0 /\ looked' = FALSE /\ readFirst' = 0 /\ readSecond' = 0
    /\ UNCHANGED <<tickets, writing, wrote, queued, pending, played, content>> /\ UNCHANGED ring

Rest == tickets = Plays /\ writing = 0 /\ queued = 0 /\ pending = 0 /\ reading = 0 /\ UNCHANGED vars

Next == PlayBegin \/ PlayFirst \/ PlaySecond \/ PlayEnd \/ HandOver \/ TakeBack
        \/ RenderTake \/ RenderLook \/ RenderFirst \/ RenderSecond \/ RenderStart \/ RenderSkip \/ Rest

Spec == Init /\ [][Next]_vars

---------------------------------------------------------------------------
\* A started ticket plays its own cue, whole.
OwnCue == content = <<played, played>>
\* The newest cue is never lost: once nothing is on its way, the last cue asked for is the last that played.
NewestPlays == (writing = 0 /\ queued = 0 /\ pending = 0 /\ reading = 0) => played = tickets
\* No cue starts after a newer one, and none twice.
OnlyNewer == [][played' # played => played' > played]_played
=============================================================================
