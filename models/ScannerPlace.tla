---------------------------- MODULE ScannerPlace ----------------------------
(***************************************************************************)
(* Where an AI tab's scanner stands among its last bubbles:                *)
(* src/scanner_place.h (scannerSpot, tailOrder, ScannerGlide), as          *)
(* src/view.cpp draws it once a round (Glenn, 2026-12-01: "can we try a    *)
(* visualization where the AI cursor (knight rider) is above the text      *)
(* bubbles I just posted?").                                               *)
(*                                                                         *)
(* After the transcript an AI's tab shows the prompts the server holds for *)
(* the AI (queued: it has not read them), the ones sent and not yet        *)
(* answered (sending), and the person's held message (held: a plain Enter, *)
(* not yet given to the AI). With transcript_style.scanner_marks_unread    *)
(* on and prompts queued, the scanner stands above them; otherwise at the  *)
(* end. A change of spot glides over Frames frames, one frame at a time;   *)
(* with reduced motion it takes its spot at once.                          *)
(*                                                                         *)
(* The environment: a prompt sent (Send) and answered by the server, into  *)
(* the queue or straight into the transcript (Answer); a message held and  *)
(* released (Hold, Release); the AI taking the whole queue (Take: the      *)
(* nudge, take_queue) or its oldest prompt (TurnEnd: a turn ended, the     *)
(* next one starts with it); the setting and reduced motion changed        *)
(* (Toggle, Reduce). The window's round (Frame) aims the glide and draws   *)
(* the tail.                                                               *)
(*                                                                         *)
(* State:                                                                  *)
(*   queued, sending, held   the bubbles after the transcript              *)
(*   marks, reduced          the setting and the person's preference       *)
(*   spot                    where the scanner stands (ScannerGlide::spot) *)
(*   left                    frames left of the glide under way, 0: none   *)
(*   tail                    what the last round drew, top to bottom: S    *)
(*                           the scanner, Q a queued bubble, N a sending   *)
(*                           one, H the held one (tailOrder)               *)
(*                                                                         *)
(* Properties:                                                             *)
(*   OneScanner       every round draws the scanner exactly once: no blank *)
(*   BubblesInOrder   the bubbles stand queued, then sending, then held,   *)
(*                    whatever the scanner does                            *)
(*   AboveUnread      a round with prompts queued and the setting on draws *)
(*                    the scanner directly above the first queued bubble;  *)
(*                    otherwise last                                       *)
(*   HeldNeverMoves   held and sending bubbles never move the scanner      *)
(*   GlideStarts      a change of spot glides all its frames (no jump),    *)
(*   GlideSteps       one a round, unless motion is reduced, and           *)
(*   GlideRests       none starts with the spot unchanged                  *)
(*   ReducedAtOnce    with reduced motion a round never glides             *)
(*   Settles          a spot left alone is reached: the glide ends         *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxQueued, Frames

VARIABLES queued, sending, held, marks, reduced, spot, left, tail, fresh

vars == <<queued, sending, held, marks, reduced, spot, left, tail, fresh>>

\* scannerSpot
Spot(m, q) == IF m /\ q > 0 THEN "above" ELSE "end"

Rep(n, x) == [i \in 1..n |-> x]

\* tailOrder
TailOrder(s, q, n, h) ==
    (IF s = "above" THEN <<"S">> ELSE <<>>) \o Rep(q, "Q") \o Rep(n, "N") \o
    (IF h THEN <<"H">> ELSE <<>>) \o (IF s = "end" THEN <<"S">> ELSE <<>>)

Items == {"S", "Q", "N", "H"}

TypeOK ==
    /\ queued \in 0..MaxQueued
    /\ sending \in 0..1
    /\ held \in BOOLEAN
    /\ marks \in BOOLEAN
    /\ reduced \in BOOLEAN
    /\ spot \in {"end", "above"}
    /\ left \in 0..Frames
    /\ tail \in Seq(Items)
    /\ fresh \in BOOLEAN

Init ==
    /\ queued = 0
    /\ sending = 0
    /\ held = FALSE
    /\ marks \in BOOLEAN
    /\ reduced \in BOOLEAN
    /\ spot = "end"
    /\ left = 0
    /\ tail = TailOrder("end", 0, 0, FALSE)
    /\ fresh = FALSE

\* What the window drew; any change in the world makes the drawing stale until the next round.
Window == <<spot, left, tail>>
Stale == fresh' = FALSE /\ UNCHANGED Window

Send ==
    /\ sending = 0
    /\ sending' = 1
    /\ UNCHANGED <<queued, held, marks, reduced>> /\ Stale
\* The server answers: queued for the AI's next turn, or into the transcript (the AI idle, or a steer).
Answer ==
    /\ sending = 1
    /\ sending' = 0
    /\ \/ queued < MaxQueued /\ queued' = queued + 1
       \/ UNCHANGED queued
    /\ UNCHANGED <<held, marks, reduced>> /\ Stale
Hold ==
    /\ ~held
    /\ held' = TRUE
    /\ UNCHANGED <<queued, sending, marks, reduced>> /\ Stale
\* The empty Enter releases the held message: it is sent.
Release ==
    /\ held
    /\ sending = 0
    /\ held' = FALSE
    /\ sending' = 1
    /\ UNCHANGED <<queued, marks, reduced>> /\ Stale
Take ==
    /\ queued > 0
    /\ queued' = 0
    /\ UNCHANGED <<sending, held, marks, reduced>> /\ Stale
TurnEnd ==
    /\ queued > 0
    /\ queued' = queued - 1
    /\ UNCHANGED <<sending, held, marks, reduced>> /\ Stale
Toggle ==
    /\ marks' = ~marks
    /\ UNCHANGED <<queued, sending, held, reduced>> /\ Stale
Reduce ==
    /\ reduced' = ~reduced
    /\ UNCHANGED <<queued, sending, held, marks>> /\ Stale

\* The window's round: ScannerGlide::aim and progress, then the tail drawn (tailOrder). `SpotOf` and `TailOf` are the
\* rules, given so that a reversed witness can break one.
FrameWith(SpotOf(_, _, _), TailOf(_, _, _, _)) ==
    LET s == SpotOf(marks, queued, held) IN
    /\ spot' = s
    /\ left' = IF reduced THEN 0
               ELSE IF s # spot THEN Frames
               ELSE IF left > 0 THEN left - 1 ELSE 0
    /\ tail' = TailOf(s, queued, sending, held)
    /\ fresh' = TRUE
    /\ UNCHANGED <<queued, sending, held, marks, reduced>>
SpotRule(m, q, h) == Spot(m, q)
Frame == FrameWith(SpotRule, TailOrder)

Next ==
    \/ Send \/ Answer \/ Hold \/ Release \/ Take \/ TurnEnd \/ Toggle \/ Reduce
    \/ Frame

\* The window's rounds are sure to come.
Spec == Init /\ [][Next]_vars /\ WF_vars(Frame)

Count(seq, x) == Len(SelectSeq(seq, LAMBDA y : y = x))
Rank(x) == CASE x = "Q" -> 1 [] x = "N" -> 2 [] x = "H" -> 3 [] OTHER -> 0
Bubbles(seq) == SelectSeq(seq, LAMBDA y : y # "S")

OneScanner == Count(tail, "S") = 1
BubblesInOrder ==
    LET b == Bubbles(tail) IN \A i, j \in 1..Len(b) : i < j => Rank(b[i]) <= Rank(b[j])
\* What the last round drew, against the state it drew from, while nothing has changed since (fresh).
AboveUnread ==
    fresh => IF marks /\ queued > 0
             THEN Len(tail) >= 2 /\ tail[1] = "S" /\ tail[2] = "Q"
             ELSE tail[Len(tail)] = "S"
HeldNeverMoves == fresh /\ queued = 0 => tail[Len(tail)] = "S"
\* Only a round moves the spot or the glide.
GlideStarts == [][spot' # spot /\ ~reduced => left' = Frames]_vars
GlideSteps == [][spot' = spot /\ left > 0 /\ left' # left /\ ~reduced => left' = left - 1]_vars
GlideRests == [][spot' = spot /\ left = 0 => left' = 0]_vars
ReducedAtOnce == [][reduced /\ <<spot, left>>' # <<spot, left>> => left' = 0]_vars
Settles == (left > 0) ~> (left = 0 \/ spot # Spot(marks, queued))

=============================================================================
