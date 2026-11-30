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
(* One session end to end: the server's supervisor (src/server/          *)
(* supervisor.cpp with server/credits.h: out at rotationExhausted after a  *)
(* usage limit, back when a turn is answered with no error), the effects   *)
(* that reach the transcript (shownInTranscript), and what the window      *)
(* draws (sync::withCredits, cursorLook; view.cpp's one bubble while out). *)
(*                                                                         *)
(* credits: "have" or "out". open: a turn runs (while out, it is the      *)
(* check). errored: the last turn ended in an error. bubbles: the "Out of  *)
(* credits" bubbles the window shows. said: transcript entries about       *)
(* credits added while out (the usage limit's error, the rotation's        *)
(* notice): none may be.                                                   *)
(*                                                                         *)
(* Three bugs this module reproduces as reversed witnesses (witnesses/):  *)
(*   WCreditsStack  each limit added a bubble: OneBubble rejects it.       *)
(*   WCreditsSaid   a limit while out was told in the transcript (the     *)
(*                  rotation's "no other signed-in account" notice):       *)
(*                  NothingSaidWhileOut rejects it.                        *)
(*   WCreditsStays  the bubble stayed once a turn was answered:            *)
(*                  BubbleOnlyWhileOut rejects it.                         *)
(***************************************************************************)
EXTENDS Naturals

Looks == {"grey", "pulse", "red", "redpulse"}

VARIABLES credits, open, errored, bubbles, said

vars == <<credits, open, errored, bubbles, said>>

TypeOK ==
    /\ credits \in {"have", "out"} /\ open \in BOOLEAN /\ errored \in BOOLEAN
    /\ bubbles \in Nat /\ said \in Nat

\* The look of the state cursor (sync::withCredits over cursorFrom, then cursorLook): a turn running while out is the
\* check, pulsing red; idle while out is red; otherwise as GreyCursor.tla draws it (busy pulses, an error is red, idle
\* is grey).
LookOf(c, o, e) ==
    IF c = "out" THEN (IF o THEN "redpulse" ELSE "red")
    ELSE IF o THEN "pulse"
    ELSE IF e THEN "red"
    ELSE "grey"
Look == LookOf(credits, open, errored)

Init == credits = "have" /\ open = FALSE /\ errored = FALSE /\ bubbles = 0 /\ said = 0

\* A prompt (or a wake) opens a turn: while out, it is the check.
Prompt ==
    /\ ~open /\ open' = TRUE /\ errored' = FALSE
    /\ UNCHANGED <<credits, bubbles, said>>

\* The turn is answered with no error: the credits are back, and the bubble goes. "stays": the window before it kept
\* the bubble.
AnsweredWith(mode) ==
    /\ open /\ open' = FALSE /\ credits' = "have"
    /\ bubbles' = IF mode = "stays" THEN bubbles ELSE 0
    /\ UNCHANGED <<errored, said>>

\* The turn ends in an error that is not a usage limit: red after it; the credits are as they were.
Error ==
    /\ open /\ open' = FALSE /\ errored' = TRUE
    /\ UNCHANGED <<credits, bubbles, said>>

\* The person stops the turn: it ends with nothing answered, the credits as they were.
Stop ==
    /\ open /\ open' = FALSE
    /\ UNCHANGED <<credits, errored, bubbles, said>>

\* The turn reaches the usage limit and no account can take the work: out of credits, one bubble, and nothing said in
\* the transcript (the limit's error is a Broken message, the rotation's notice is the log's). "stack": a bubble per
\* limit; "said": the limit told in the transcript while out.
LimitWith(mode) ==
    /\ open /\ open' = FALSE /\ errored' = TRUE /\ credits' = "out"
    /\ bubbles' = IF mode = "stack" THEN bubbles + 1 ELSE 1
    /\ said' = IF mode = "said" /\ credits = "out" THEN said + 1 ELSE said

\* The server restarts: what it held in memory is gone, the credits and the error with it.
Restart ==
    /\ open' = FALSE /\ errored' = FALSE /\ credits' = "have" /\ bubbles' = 0
    /\ UNCHANGED said

NextWith(mode) ==
    Prompt \/ AnsweredWith(mode) \/ Error \/ Stop \/ LimitWith(mode) \/ Restart

Spec == Init /\ [][NextWith("fixed")]_vars

\* ---- Properties ----

\* One bubble, never stacked.
OneBubble == bubbles <= 1

\* The bubble shows exactly while the AI is out of credits: it goes when they are back.
BubbleOnlyWhileOut == (bubbles > 0) <=> (credits = "out")

\* Nothing about credits is added to the transcript while out.
NothingSaidWhileOut == said = 0

\* While out: the check pulses red, and the cursor is red when it stops.
PulseWhileChecking == credits = "out" /\ open => Look = "redpulse"
RedWhileOut == credits = "out" /\ ~open => Look = "red"

LookTyped == Look \in Looks

\* Bounds for TLC: the counters stop where a broken mode has already shown itself.
Bounded == bubbles <= 3 /\ said <= 3

=============================================================================
