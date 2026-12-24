----------------------------- MODULE PressedLook -----------------------------
(***************************************************************************)
(* What a press shows ahead of the server, and what it may never show:      *)
(* grey, which means "this AI is stopped and waiting for input" (AppSync-   *)
(* Cursor.tla GreyMeansStopped). Carried from v1.0.80 models/PressedLook.   *)
(*                                                                         *)
(* One AI tab and its session, from the window's side (app/window/          *)
(* pressed_prompts.h, WindowShell::press_prompt and sync_from_engine). The  *)
(* window presses: a prompt sent ("send") or a stop ("stop"); each is a     *)
(* command (acts), numbered from 1, which the server applies in order       *)
(* (applied: the outbox, app/sync/prompt_outbox.h). A send pressed is       *)
(* outgoing until the window hears a state that applied it, or its          *)
(* refusal.                                                                *)
(*                                                                         *)
(* The server's half: whether the AI is at work (sTurn) and the commands it *)
(* applied, taking or failing each. The window's: the newest state it heard *)
(* (hTurn, hApplied) and what it pressed.                                   *)
(*                                                                         *)
(* The looks: "pulse" (the AI at work: the strip) and "grey" (the idle      *)
(* cell). A press may show the pulse ahead of the server, never grey.       *)
(*                                                                         *)
(* v1's model also has a goal set (`/goal <text>`) and a new session's page *)
(* (Command-N). v2 has neither press yet: they come back into this model    *)
(* with the code that makes them (PORT.md, D3).                             *)
(*                                                                         *)
(* Fault, for the reversed witnesses (witnesses/WPressed*.cfg):             *)
(*   "stop-grey"   a stop pressed shows the idle cell at once, ahead of the *)
(*                 server, which still shows the AI at work.                *)
(*                 GreyFromServerIdle rejects it.                           *)
(*   "send-stays"  a press kept after the server's state holds it.          *)
(*                 PressEndsWhenHeld rejects it.                            *)
(*   "send-late"   a press shows nothing until the server's state does      *)
(*                 (v2's window before this). PressedIsNeverGrey rejects it. *)
(*   "ack-ends"    a press ended by the server's answer to the command, not *)
(*                 by a state that applied it: the bubble gone and the cell *)
(*                 grey for the frames between. PressEndsNoSooner rejects   *)
(*                 it.                                                      *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxAct, Fault

VARIABLES sTurn, applied, acts, taken, hTurn, hApplied, outgoing, stopping

vars == <<sTurn, applied, acts, taken, hTurn, hApplied, outgoing, stopping>>
server == <<sTurn, applied, taken>>
window == <<hTurn, hApplied, outgoing, stopping>>

TypeOK ==
    /\ sTurn \in BOOLEAN /\ applied \in 0..MaxAct /\ taken \in 0..MaxAct
    /\ acts \in Seq({"send", "stop"}) /\ Len(acts) <= MaxAct /\ applied <= taken /\ taken <= Len(acts)
    /\ hTurn \in BOOLEAN /\ hApplied \in 0..applied /\ outgoing \subseteq 1..MaxAct /\ stopping \subseteq 1..MaxAct

\* The cursor the server's state gives the window, and the one it shows (PressedPrompts::shown): a send pressed and not
\* yet applied shows the AI at work over the server's idle; nothing a press does shows idle.
Served == IF hTurn THEN "busy" ELSE "idle"
Shown ==
    IF Fault = "stop-grey" /\ stopping # {} /\ Served = "busy" THEN "idle"
    ELSE IF Served = "idle" /\ outgoing # {} /\ Fault # "send-late" THEN "busy"
    ELSE Served
Look == IF Shown = "idle" THEN "grey" ELSE "pulse"

Init ==
    /\ sTurn = FALSE /\ applied = 0 /\ acts = <<>> /\ taken = 0
    /\ hTurn = FALSE /\ hApplied = 0 /\ outgoing = {} /\ stopping = {}

\* ---- The person's presses ----
PressSend ==
    /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, "send") /\ outgoing' = outgoing \cup {Len(acts) + 1}
    /\ UNCHANGED <<hTurn, hApplied, stopping>> /\ UNCHANGED server
PressStop ==
    /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, "stop")
    /\ stopping' = IF Fault = "stop-grey" THEN stopping \cup {Len(acts) + 1} ELSE stopping
    /\ UNCHANGED <<hTurn, hApplied, outgoing>> /\ UNCHANGED server

\* ---- The server ----
\* It takes the next command into its outbox, and answers.
Take == taken < Len(acts) /\ taken' = taken + 1 /\ UNCHANGED <<sTurn, applied, acts>> /\ UNCHANGED window
\* It applies the next one it took: a prompt taken by the driver (the AI at work) or failed; a stop.
Apply ==
    /\ applied < taken /\ applied' = applied + 1
    /\ IF acts[applied + 1] = "send" THEN sTurn' \in {sTurn, TRUE} ELSE sTurn' \in {sTurn, FALSE}
    /\ UNCHANGED <<acts, taken>> /\ UNCHANGED window
\* The turn ends; or new work starts (a queued prompt at a turn's end, a bus message).
TurnEnds == sTurn /\ sTurn' = FALSE /\ UNCHANGED <<applied, taken, acts>> /\ UNCHANGED window
Work == ~sTurn /\ sTurn' = TRUE /\ UNCHANGED <<applied, taken, acts>> /\ UNCHANGED window

\* ---- The window hears a state (tick_window_sync, then sync_from_engine) ----
Hear ==
    /\ hTurn' = sTurn /\ hApplied' = applied
    /\ outgoing' = CASE Fault = "send-stays" -> outgoing
                     [] Fault = "ack-ends" -> {x \in outgoing : x > taken}
                     [] OTHER -> {x \in outgoing : x > applied}
    /\ stopping' = {x \in stopping : x > applied \/ sTurn}
    /\ UNCHANGED acts /\ UNCHANGED server

Next == PressSend \/ PressStop \/ Take \/ Apply \/ TurnEnds \/ Work \/ Hear

Spec == Init /\ [][Next]_vars

\* ---- Properties ----
\* Grey only from the server's idle: no press shows the idle cell ahead of the server.
GreyFromServerIdle == Look = "grey" => ~hTurn
\* A send pressed and not yet applied never shows grey.
PressedIsNeverGrey == outgoing # {} => Look = "pulse"
\* The pressed look ends once the state heard has applied the press, and no sooner.
PressEndsWhenHeld == \A x \in outgoing : x > hApplied
PressEndsNoSooner == \A x \in 1..Len(acts) : acts[x] = "send" /\ x > hApplied => x \in outgoing
=============================================================================
