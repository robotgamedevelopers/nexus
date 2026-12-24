------------------------------ MODULE UiAudioSlotsTrace ------------------------------
(***************************************************************************)
(* Trace validation: a trace of the real voice's ring (UiAudio::play,       *)
(* handOver, takeBack, start), written by tests/ui_audio_walk.cpp (slots) *)
(* as UiAudioSlotsTraceData.tla, is a behaviour of UiAudioSlots.tla at the  *)
(* code's own capacity (TraceSlots, kSlots). One call of the code is        *)
(* several steps of the spec (play's three writes; a render's take, read    *)
(* and start): the steps inside a call are silent, and the one that ends it *)
(* must reach the code's state. A call the spec cannot finish there is a    *)
(* deadlock.                                                                *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, UiAudioSlotsTraceData

VARIABLES tickets, writing, wrote, ticketOf, wordsOf, queued, pending, reading, read, played, content, i

Q == INSTANCE UiAudioSlots WITH K <- TraceSlots, Plays <- TracePlays, Guard <- TRUE

Is(r) ==
    /\ tickets' = r.tickets /\ (queued' # 0) = r.waiting /\ pending' = r.pending
    /\ content' = r.content                              \* whose cue the code's render plays
    /\ \A s \in 0 .. TraceSlots - 1 : ticketOf'[s] = r.slots[s + 1]

Within(r) ==
    CASE r.op = "play"   -> Q!PlayBegin \/ Q!PlayWords
      [] r.op = "render" -> Q!RenderTake \/ Q!RenderRead
      [] OTHER           -> FALSE
Ends(r) ==
    CASE r.op = "play"   -> Q!PlayEnd
      [] r.op = "hand"   -> Q!HandOver
      [] r.op = "back"   -> Q!TakeBack
      [] r.op = "render" -> Q!RenderStart \/ Q!RenderSkip
      [] OTHER           -> FALSE

traceVars == <<tickets, writing, wrote, ticketOf, wordsOf, queued, pending, reading, read, played, content, i>>

TraceInit == Q!Init /\ i = 1
TraceNext ==
    /\ i <= Len(Trace)
    /\ \/ Within(Trace[i]) /\ i' = i
       \/ Ends(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

ASSUME Len(Trace) >= 1

TypeOK == Q!TypeOK
OwnCue == Q!OwnCue
NewestPlays == Q!NewestPlays
=============================================================================
