---------------------------- MODULE OutOfCredits ----------------------------
(***************************************************************************)
(* Out of credits (Glenn, 2026-11-30: "It is important to show a dark red  *)
(* bubble "Out of credits" with bold white text when an AI is out of       *)
(* credits.", "once this is up, i don't want to see additional reports or *)
(* text about being out of credits, just keep the cursor red.", "check    *)
(* that we're still otu of credits, if so, pulse the red cursor while you  *)
(* are working, and stop. red." and "if we are no longer out of credits,  *)
(* return to blue and remove the "Out of credits" bubble").                *)
(*                                                                         *)
(* Held (the owner, 2026-11-30: "I'd like to use use the account          *)
(* ethically, without attempting to circumvent any limits or try to put   *)
(* any additional load onto anthropic's services."): out, with a reset     *)
(* time the harness gave that has not come, no turn opens on the account   *)
(* but the person's own prompt. A wake, a bus message, a goal reminder, a  *)
(* queued prompt and a recovery (Server) wait for the reset time. With no  *)
(* reset time, a prompt or a wake is the check, as before.                 *)
(*                                                                         *)
(* One session end to end: the server's supervisor (src/server/          *)
(* supervisor.cpp with server/credits.h: out at rotationExhausted after a  *)
(* usage limit, back when a turn is answered with no error, held while    *)
(* creditsHeld), the effects that reach the transcript                     *)
(* (shownInTranscript), and what the window draws (sync::withCredits,      *)
(* cursorLook; view.cpp's one bubble while out).                           *)
(*                                                                         *)
(* credits: "have" or "out". held: out with a reset time ahead. open: a   *)
(* turn runs (while out, it is the check). errored: the last turn ended in *)
(* an error. bubbles: the "Out of credits" bubbles the window shows. said: *)
(* transcript entries about credits added while out (the usage limit's     *)
(* error, the rotation's notice): none may be. sent: turns the person did  *)
(* not type opened while held: none may be.                                *)
(*                                                                         *)
(* Four bugs this module reproduces as reversed witnesses (witnesses/):   *)
(*   WCreditsStack  each limit added a bubble: OneBubble rejects it.       *)
(*   WCreditsSaid   a limit while out was told in the transcript (the     *)
(*                  rotation's "no other signed-in account" notice):       *)
(*                  NothingSaidWhileOut rejects it.                        *)
(*   WCreditsStays  the bubble stayed once a turn was answered:            *)
(*                  BubbleOnlyWhileOut rejects it.                         *)
(*   WCreditsSent   a wake or a bus message opened a turn before the reset *)
(*                  time (the server before the hold, which logged the     *)
(*                  same limit about 70 times): NothingSentWhileHeld       *)
(*                  rejects it.                                            *)
(***************************************************************************)
EXTENDS Naturals

Looks == {"grey", "pulse", "red", "redpulse"}

VARIABLES credits, held, open, errored, bubbles, said, sent

vars == <<credits, held, open, errored, bubbles, said, sent>>

TypeOK ==
    /\ credits \in {"have", "out"} /\ held \in BOOLEAN /\ open \in BOOLEAN /\ errored \in BOOLEAN
    /\ bubbles \in Nat /\ said \in Nat /\ sent \in Nat

\* The look of the state cursor (sync::withCredits over cursorFrom, then cursorLook): a turn running while out is the
\* check, pulsing red; idle while out is red; otherwise as GreyCursor.tla draws it (busy pulses, an error is red, idle
\* is grey).
LookOf(c, o, e) ==
    IF c = "out" THEN (IF o THEN "redpulse" ELSE "red")
    ELSE IF o THEN "pulse"
    ELSE IF e THEN "red"
    ELSE "grey"
Look == LookOf(credits, open, errored)

Init ==
    credits = "have" /\ held = FALSE /\ open = FALSE /\ errored = FALSE /\ bubbles = 0 /\ said = 0 /\ sent = 0

\* The person's own prompt opens a turn: while out, it is the check, held or not.
Prompt ==
    /\ ~open /\ open' = TRUE /\ errored' = FALSE
    /\ UNCHANGED <<credits, held, bubbles, said, sent>>

\* A turn the person did not type opens (a wake, a bus message, a goal reminder, a queued prompt, a recovery): only
\* while not held (Supervisor::creditsHeld). "sent": the server before the hold, which opened it anyway.
ServerTurnWith(mode) ==
    /\ ~open /\ (~held \/ mode = "sent")
    /\ open' = TRUE /\ errored' = FALSE
    /\ sent' = IF held THEN sent + 1 ELSE sent
    /\ UNCHANGED <<credits, held, bubbles, said>>

\* The reset time the harness gave comes: nothing is held any more (the credits are still out until a turn is answered).
ResetComes ==
    /\ held /\ held' = FALSE
    /\ UNCHANGED <<credits, open, errored, bubbles, said, sent>>

\* The turn is answered with no error: the credits are back, and the bubble goes. "stays": the window before it kept
\* the bubble.
AnsweredWith(mode) ==
    /\ open /\ open' = FALSE /\ credits' = "have" /\ held' = FALSE
    /\ bubbles' = IF mode = "stays" THEN bubbles ELSE 0
    /\ UNCHANGED <<errored, said, sent>>

\* The turn ends in an error that is not a usage limit: red after it; the credits are as they were.
Error ==
    /\ open /\ open' = FALSE /\ errored' = TRUE
    /\ UNCHANGED <<credits, held, bubbles, said, sent>>

\* The person stops the turn: it ends with nothing answered, the credits as they were.
Stop ==
    /\ open /\ open' = FALSE
    /\ UNCHANGED <<credits, held, errored, bubbles, said, sent>>

\* The turn reaches the usage limit and no account can take the work: out of credits, one bubble, and nothing said in
\* the transcript (the limit's error is a Broken message, the rotation's notice is the log's); held when the harness
\* gave a reset time still ahead, else not. "stack": a bubble per limit; "said": the limit told in the transcript while
\* out.
LimitWith(mode) ==
    /\ open /\ open' = FALSE /\ errored' = TRUE /\ credits' = "out"
    /\ held' \in BOOLEAN
    /\ bubbles' = IF mode = "stack" THEN bubbles + 1 ELSE 1
    /\ said' = IF mode = "said" /\ credits = "out" THEN said + 1 ELSE said
    /\ UNCHANGED sent

\* The server restarts: what it held in memory is gone, the credits, the hold and the error with it.
Restart ==
    /\ open' = FALSE /\ errored' = FALSE /\ credits' = "have" /\ held' = FALSE /\ bubbles' = 0
    /\ UNCHANGED <<said, sent>>

NextWith(mode) ==
    Prompt \/ ServerTurnWith(mode) \/ ResetComes \/ AnsweredWith(mode) \/ Error \/ Stop \/ LimitWith(mode) \/ Restart

Spec == Init /\ [][NextWith("fixed")]_vars

\* ---- Properties ----

\* One bubble, never stacked.
OneBubble == bubbles <= 1

\* The bubble shows exactly while the AI is out of credits: it goes when they are back.
BubbleOnlyWhileOut == (bubbles > 0) <=> (credits = "out")

\* Nothing about credits is added to the transcript while out.
NothingSaidWhileOut == said = 0

\* Held only while out.
HeldOnlyWhileOut == held => credits = "out"

\* Before the reset time the harness gave, no turn opens on the account that the person did not type.
NothingSentWhileHeld == sent = 0

\* While out: the check pulses red, and the cursor is red when it stops.
PulseWhileChecking == credits = "out" /\ open => Look = "redpulse"
RedWhileOut == credits = "out" /\ ~open => Look = "red"

LookTyped == Look \in Looks

\* Bounds for TLC: the counters stop where a broken mode has already shown itself.
Bounded == bubbles <= 3 /\ said <= 3 /\ sent <= 3

=============================================================================
