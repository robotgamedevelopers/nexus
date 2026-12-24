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
(* outgoing until the window hears a state that applied it, or an answer    *)
(* that gives it no place to wait for (gone): a refusal, which the server   *)
(* never applies, or the answer of a server of another version, which does. *)
(* A send with files is outgoing as 0 from the press; it becomes a command  *)
(* when the last file arrived, or nothing when one did not.                 *)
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
(*   "gone-stays"  a press kept after an answer that gave it no place:      *)
(*                 at work for ever. PressEndsWhenHeld rejects it.          *)
(*   "ack-ends"    a press ended by the server's answer to the command, not *)
(*                 by a state that applied it: the bubble gone and the cell *)
(*                 grey for the frames between. PressEndsNoSooner rejects   *)
(*                 it.                                                      *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxAct, Fault

VARIABLES sTurn, applied, acts, taken, refused, unplaced, hTurn, hApplied, hGone, outgoing, stopping

vars == <<sTurn, applied, acts, taken, refused, unplaced, hTurn, hApplied, hGone, outgoing, stopping>>
server == <<sTurn, applied, taken, refused, unplaced>>
window == <<hTurn, hApplied, hGone, outgoing, stopping>>
Gone == refused \cup unplaced

TypeOK ==
    /\ sTurn \in BOOLEAN /\ applied \in 0..MaxAct /\ taken \in 0..MaxAct
    /\ acts \in Seq({"send", "stop"}) /\ Len(acts) <= MaxAct /\ applied <= taken /\ taken <= Len(acts)
    /\ refused \subseteq 1..taken /\ unplaced \subseteq 1..taken /\ refused \cap unplaced = {} /\ hGone \subseteq Gone
    /\ hTurn \in BOOLEAN /\ hApplied \in 0..applied /\ outgoing \subseteq 0..MaxAct /\ stopping \subseteq 1..MaxAct

\* The cursor the server's state gives the window, and the one it shows (PressedPrompts::shown): a send pressed and not
\* yet applied shows the AI at work over the server's idle; nothing a press does shows idle.
Served == IF hTurn THEN "busy" ELSE "idle"
Shown ==
    IF Fault = "stop-grey" /\ stopping # {} /\ Served = "busy" THEN "idle"
    ELSE IF Served = "idle" /\ outgoing # {} /\ Fault # "send-late" THEN "busy"
    ELSE Served
Look == IF Shown = "idle" THEN "grey" ELSE "pulse"

Init ==
    /\ sTurn = FALSE /\ applied = 0 /\ acts = <<>> /\ taken = 0 /\ refused = {} /\ unplaced = {}
    /\ hTurn = FALSE /\ hApplied = 0 /\ hGone = {} /\ outgoing = {} /\ stopping = {}

\* ---- The person's presses ----
PressSend ==
    /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, "send") /\ outgoing' = outgoing \cup {Len(acts) + 1}
    /\ UNCHANGED <<hTurn, hApplied, hGone, stopping>> /\ UNCHANGED server
\* A send with files: pressed, then sent when they arrived, or failed.
PressFiles ==
    /\ 0 \notin outgoing /\ outgoing' = outgoing \cup {0}
    /\ UNCHANGED <<acts, hTurn, hApplied, hGone, stopping>> /\ UNCHANGED server
FilesArrive ==
    /\ 0 \in outgoing /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, "send") /\ outgoing' = (outgoing \ {0}) \cup {Len(acts) + 1}
    /\ UNCHANGED <<hTurn, hApplied, hGone, stopping>> /\ UNCHANGED server
FilesFail ==
    /\ 0 \in outgoing /\ outgoing' = outgoing \ {0}
    /\ UNCHANGED <<acts, hTurn, hApplied, hGone, stopping>> /\ UNCHANGED server
PressStop ==
    /\ Len(acts) < MaxAct
    /\ acts' = Append(acts, "stop")
    /\ stopping' = IF Fault = "stop-grey" THEN stopping \cup {Len(acts) + 1} ELSE stopping
    /\ UNCHANGED <<hTurn, hApplied, hGone, outgoing>> /\ UNCHANGED server

\* ---- The server ----
\* It takes the next command into its outbox, and answers with its place; or with none; or it refuses the command.
Take ==
    /\ taken < Len(acts) /\ taken' = taken + 1
    /\ UNCHANGED <<sTurn, applied, acts, refused, unplaced>> /\ UNCHANGED window
TakeUnplaced ==
    /\ taken < Len(acts) /\ taken' = taken + 1 /\ unplaced' = unplaced \cup {taken + 1}
    /\ UNCHANGED <<sTurn, applied, acts, refused>> /\ UNCHANGED window
Refuse ==
    /\ taken < Len(acts) /\ taken' = taken + 1 /\ refused' = refused \cup {taken + 1}
    /\ UNCHANGED <<sTurn, applied, acts, unplaced>> /\ UNCHANGED window
\* It applies the next one it took: a prompt taken by the driver (the AI at work) or failed; a stop.
Waiting == {x \in (applied + 1)..taken : x \notin refused}
Apply ==
    \E x \in Waiting :
        /\ \A y \in Waiting : x <= y
        /\ applied' = x
        /\ IF acts[x] = "send" THEN sTurn' \in {sTurn, TRUE} ELSE sTurn' \in {sTurn, FALSE}
        /\ UNCHANGED <<acts, taken, refused, unplaced>> /\ UNCHANGED window
\* The turn ends; or new work starts (a queued prompt at a turn's end, a bus message).
TurnEnds == sTurn /\ sTurn' = FALSE /\ UNCHANGED <<applied, taken, refused, unplaced, acts>> /\ UNCHANGED window
Work == ~sTurn /\ sTurn' = TRUE /\ UNCHANGED <<applied, taken, refused, unplaced, acts>> /\ UNCHANGED window

\* ---- The window hears the answers and a state (tick_window_sync, then sync_from_engine) ----
Kept(x) == x > applied /\ x \notin Gone
Hear ==
    /\ hTurn' = sTurn /\ hApplied' = applied /\ hGone' = Gone
    /\ outgoing' = CASE Fault = "send-stays" -> outgoing
                     [] Fault = "gone-stays" -> {x \in outgoing : x = 0 \/ x > applied \/ x \in Gone}
                     [] Fault = "ack-ends" -> {x \in outgoing : x = 0 \/ x > taken}
                     [] OTHER -> {x \in outgoing : x = 0 \/ Kept(x)}
    /\ stopping' = {x \in stopping : x > applied \/ sTurn}
    /\ UNCHANGED acts /\ UNCHANGED server

Next == PressSend \/ PressFiles \/ FilesArrive \/ FilesFail \/ PressStop \/ Take \/ TakeUnplaced \/ Refuse \/ Apply \/ TurnEnds \/ Work \/ Hear

Spec == Init /\ [][Next]_vars

\* ---- Properties ----
\* Grey only from the server's idle: no press shows the idle cell ahead of the server.
GreyFromServerIdle == Look = "grey" => ~hTurn
\* A send pressed and not yet applied never shows grey.
PressedIsNeverGrey == outgoing # {} => Look = "pulse"
\* The pressed look ends once the state heard has applied the press, or its answer gave it no place, and no sooner.
PressEndsWhenHeld == \A x \in outgoing : x = 0 \/ (x > hApplied /\ x \notin hGone)
PressEndsNoSooner == \A x \in 1..Len(acts) : acts[x] = "send" /\ x > hApplied /\ x \notin hGone => x \in outgoing
=============================================================================
