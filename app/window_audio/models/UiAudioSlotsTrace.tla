------------------------------ MODULE UiAudioSlotsTrace ------------------------------
(***************************************************************************)
(* Trace validation: a trace of the real voice's ring (UiAudio::play,       *)
(* handOver, takeBack, start), written by tests/ui_audio_walk.cpp as        *)
(* UiAudioSlotsTraceData.tla, is a behaviour of UiAudioSlots.tla at the     *)
(* code's own capacity (TraceSlots, kSlots).                                *)
(*                                                                         *)
(* The walk stops the code half way through play's writing of a slot and    *)
(* half way through a render's reading of one (UiAudio::half_way_), and     *)
(* renders in the first and presses in the second, so the two threads'      *)
(* overlaps are in the trace. Each record is one to three steps of the spec;  *)
(* the last must reach the code's state, whose cue the render started       *)
(* included, word by word. One the spec cannot finish there is a deadlock.  *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, UiAudioSlotsTraceData

VARIABLES tickets, writing, wrote, ticketOf, first, second, queued, pending, reading, looked, readFirst, readSecond, played,
          content, i

Q == INSTANCE UiAudioSlots WITH K <- TraceSlots, Plays <- TracePlays, Fault <- "none"

Is(r) ==
    /\ tickets' = r.tickets /\ (queued' # 0) = r.waiting /\ pending' = r.pending
    /\ content' = r.content                              \* whose words the cue is that the code's render last started
    /\ \A s \in 0 .. TraceSlots - 1 : ticketOf'[s] = r.slots[s + 1]

Within(r) ==
    CASE r.op = "half-written" -> Q!PlayBegin
      [] r.op = "play"         -> Q!PlaySecond
      [] r.op = "half-read"    -> Q!RenderTake \/ Q!RenderLook
      [] r.op = "render"       -> Q!RenderSecond
      [] r.op = "skip"         -> Q!RenderTake
      [] OTHER                 -> FALSE
Ends(r) ==
    CASE r.op = "half-written" -> Q!PlayFirst
      [] r.op = "play"         -> Q!PlayEnd
      [] r.op = "half-read"    -> Q!RenderFirst
      [] r.op = "render"       -> Q!RenderStart \/ Q!RenderSkip
      [] r.op = "skip"         -> Q!RenderSkip
      [] r.op = "hand"         -> Q!HandOver
      [] r.op = "back"         -> Q!TakeBack
      [] OTHER                 -> FALSE

traceVars == <<tickets, writing, wrote, ticketOf, first, second, queued, pending, reading, looked, readFirst, readSecond,
               played, content, i>>

ASSUME Len(Trace) >= 1

TraceInit == Q!Init /\ i = 1
TraceNext ==
    /\ i <= Len(Trace)
    /\ \/ Within(Trace[i]) /\ i' = i
       \/ Ends(Trace[i]) /\ Is(Trace[i]) /\ i' = i + 1
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars
TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
OwnCue == Q!OwnCue
NewestPlays == Q!NewestPlays
=============================================================================
