----------------------------- MODULE SteerPlace -----------------------------
(***************************************************************************)
(* Where a message steered into a running turn stands in the transcript   *)
(* (Glenn, 2026-11-30: "When I press enter to force prompt into the AI,   *)
(* please don't put the bubble *ABOVE* the text I forced into" and        *)
(* "Ignore the CLA should have been below all that.").                     *)
(*                                                                         *)
(* The supervisor (src/server/supervisor.h) gathers the AI's text of the  *)
(* open turn, piece by piece, as one block still growing: in memory, and  *)
(* drawn after the stored transcript. The block goes into the stored      *)
(* transcript at its end (text-end, a tool line or the turn's done). A    *)
(* message the person or another AI sends while the turn runs is taken   *)
(* into the turn at once (Supervisor::into, queueIntoTurn: a steer, a     *)
(* follow-up or an empty Enter's queue): its entry goes into the stored   *)
(* transcript then. So the block still growing closes first, at that      *)
(* point, and the AI's text after it gathers as a new block below it.     *)
(*                                                                         *)
(* Each piece of the AI's text is numbered by when it streamed; each      *)
(* person's entry carries how many pieces had streamed when it was taken  *)
(* in. What a window is sent is the stored transcript and then the block *)
(* still growing; a window that reconnects starts again from that state.  *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness (none for the spec):   *)
(*   noflush  the steer's entry goes into the transcript while the block   *)
(*            stays open, so the reply so far is drawn below it (the code  *)
(*            before this module: the bubble above the AI's text)          *)
(***************************************************************************)
EXTENDS Naturals, Sequences

CONSTANTS MaxPieces,    \* pieces of the AI's text, in all
          MaxSteers,    \* messages taken into a running turn, in all
          MaxTurns,     \* turns, in all
          Fault

VARIABLES turn,     \* a turn is open
          pieces,   \* the pieces of the AI's text streamed so far
          open,     \* the pieces of the block still growing, in order (in memory: drawn after the transcript)
          log,      \* the stored transcript, entry by entry
          steers,   \* messages taken into a running turn so far
          turns,    \* turns begun so far
          win       \* what a window holds: the last state it was sent, or nothing after its link went

vars == <<turn, pieces, open, log, steers, turns, win>>

Range(q) == {q[i] : i \in 1..Len(q)}

AI(ps) == [k |-> "ai", ps |-> ps, seen |-> 0]
Person(n) == [k |-> "person", ps |-> <<>>, seen |-> n]

\* The open block as the transcript's next entry: none when nothing grows.
Flushed(l, o) == IF o = <<>> THEN l ELSE Append(l, AI(o))

\* What every window is sent: the stored transcript, then the block still growing.
Shown == Flushed(log, open)

Init == /\ turn = FALSE /\ pieces = 0 /\ open = <<>> /\ log = <<>> /\ steers = 0 /\ turns = 0
        /\ win = <<>>

\* The person's prompt opens a turn.
Send == /\ ~turn /\ turns < MaxTurns
        /\ turn' = TRUE /\ turns' = turns + 1
        /\ log' = Append(log, Person(pieces))
        /\ UNCHANGED <<pieces, open, steers, win>>

\* A piece of the AI's text streams in: it grows the open block.
Text == /\ turn /\ pieces < MaxPieces
        /\ pieces' = pieces + 1
        /\ open' = Append(open, pieces + 1)
        /\ UNCHANGED <<turn, log, steers, turns, win>>

\* The block ends (text-end, or a tool line after it): it goes into the stored transcript. An end with nothing growing
\* adds nothing, as the code's empty block adds nothing.
End == /\ turn
       /\ log' = Flushed(log, open) /\ open' = <<>>
       /\ UNCHANGED <<turn, pieces, steers, turns, win>>

\* A message taken into the running turn (a steer, a follow-up, an empty Enter's queue, another AI's bus message): the
\* block growing closes here, and the message's entry stands below it.
Steer == /\ turn /\ steers < MaxSteers
         /\ steers' = steers + 1
         /\ IF Fault = "noflush"
            THEN log' = Append(log, Person(pieces)) /\ UNCHANGED open
            ELSE log' = Append(Flushed(log, open), Person(pieces)) /\ open' = <<>>
         /\ UNCHANGED <<turn, pieces, turns, win>>

\* The turn's done: the block still growing goes in, and the turn closes.
Done == /\ turn
        /\ log' = Flushed(log, open) /\ open' = <<>> /\ turn' = FALSE
        /\ UNCHANGED <<pieces, steers, turns, win>>

\* A window is sent the state (a window that reconnects starts again from it).
Sync == /\ win' = Shown
        /\ UNCHANGED <<turn, pieces, open, log, steers, turns>>

\* A window's link goes: it holds nothing until it is sent the state again.
Lose == /\ win' = <<>>
        /\ UNCHANGED <<turn, pieces, open, log, steers, turns>>

Next == Send \/ Text \/ End \/ Steer \/ Done \/ Sync \/ Lose

Spec == Init /\ [][Next]_vars

(* ---- the properties ---- *)

TypeOK == /\ turn \in BOOLEAN /\ pieces \in 0..MaxPieces /\ steers \in 0..MaxSteers /\ turns \in 0..MaxTurns
          /\ \A i \in 1..Len(log) : log[i].k \in {"ai", "person"}
          /\ \A i \in 1..Len(open) : open[i] \in 1..pieces

\* In entries t, every person's entry stands below each piece of the AI's text that streamed before it was taken in, and
\* above each that streamed after.
PlacedIn(t) == \A i, j \in 1..Len(t) :
    (t[i].k = "person" /\ t[j].k = "ai") => \A p \in Range(t[j].ps) : (p <= t[i].seen) <=> (j < i)

\* What every window is sent, and so what a window that reconnects draws.
Placed == PlacedIn(Shown)

\* The stored transcript alone, as a server started again reads it.
StoredPlaced == PlacedIn(log)

\* What a window holds.
WindowPlaced == PlacedIn(win)

\* Every piece the AI streamed shows once, in the order it streamed.
AIText(t) == LET ai == SelectSeq(t, LAMBDA e : e.k = "ai")
                 Cat[n \in 0..Len(ai)] == IF n = 0 THEN <<>> ELSE Cat[n - 1] \o ai[n].ps
             IN Cat[Len(ai)]
EachPieceOnce == AIText(Shown) = [n \in 1..pieces |-> n]

Safety == TypeOK /\ Placed /\ StoredPlaced /\ WindowPlaced /\ EachPieceOnce
=============================================================================
