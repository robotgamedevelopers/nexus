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
(* The AI's text after the cut goes on the block the cut closed, until the *)
(* driver ends that block: each AI entry says whether it goes on the AI   *)
(* entry before it (`on`, Effect::continues, Supervisor::continuing), so   *)
(* a window that hides the message draws the pieces of one block as one  *)
(* text, and never joins two blocks. `bs` says of each piece whether it   *)
(* began a block of the driver's: the model's own, not the code's.        *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness (none for the spec):   *)
(*   noflush  the steer's entry goes into the transcript while the block   *)
(*            stays open, so the reply so far is drawn below it (the code  *)
(*            before this module: the bubble above the AI's text)          *)
(*   nocontinue  a cut never marks the text after it as going on its      *)
(*            block, so the pieces of one block draw apart (a link cut in *)
(*            two drew as `[name` and `](url)`, 2026-11-30)                *)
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
          win,      \* what a window holds: the last state it was sent, or nothing after its link went
          cont,     \* the block still growing goes on the AI entry before it (Supervisor::continuing)
          fresh,    \* the driver ended its block: the next piece begins one
          bs        \* bs[p]: piece p began a block of the driver's

vars == <<turn, pieces, open, log, steers, turns, win, cont, fresh, bs>>

Range(q) == {q[i] : i \in 1..Len(q)}

AI(ps, on) == [k |-> "ai", ps |-> ps, seen |-> 0, on |-> on]
Person(n) == [k |-> "person", ps |-> <<>>, seen |-> n, on |-> FALSE]

\* The open block as the transcript's next entry, going on the AI entry before it when cont says so: none when nothing
\* grows.
Flushed(l, o) == IF o = <<>> THEN l ELSE Append(l, AI(o, cont))

\* What every window is sent: the stored transcript, then the block still growing.
Shown == Flushed(log, open)

Init == /\ turn = FALSE /\ pieces = 0 /\ open = <<>> /\ log = <<>> /\ steers = 0 /\ turns = 0
        /\ win = <<>> /\ cont = FALSE /\ fresh = TRUE /\ bs = <<>>

\* The person's prompt opens a turn.
Send == /\ ~turn /\ turns < MaxTurns
        /\ turn' = TRUE /\ turns' = turns + 1
        /\ log' = Append(log, Person(pieces))
        /\ UNCHANGED <<pieces, open, steers, win, cont, fresh, bs>>

\* A piece of the AI's text streams in: it grows the open block.
Text == /\ turn /\ pieces < MaxPieces
        /\ pieces' = pieces + 1
        /\ open' = Append(open, pieces + 1)
        /\ bs' = Append(bs, fresh) /\ fresh' = FALSE
        /\ UNCHANGED <<turn, log, steers, turns, win, cont>>

\* The block ends (text-end, or a tool line after it): it goes into the stored transcript. An end with nothing growing
\* adds nothing, as the code's empty block adds nothing.
End == /\ turn
       /\ log' = Flushed(log, open) /\ open' = <<>>
       /\ cont' = FALSE /\ fresh' = TRUE
       /\ UNCHANGED <<turn, pieces, steers, turns, win, bs>>

\* A message taken into the running turn (a steer, a follow-up, an empty Enter's queue, another AI's bus message): the
\* block growing closes here, and the message's entry stands below it.
Steer == /\ turn /\ steers < MaxSteers
         /\ steers' = steers + 1
         /\ IF Fault = "noflush"
            THEN log' = Append(log, Person(pieces)) /\ UNCHANGED open
            ELSE log' = Append(Flushed(log, open), Person(pieces)) /\ open' = <<>>
         \* what streams next goes on the block cut here, or on the one an earlier cut left open
         /\ cont' = IF Fault = "nocontinue" THEN FALSE ELSE cont \/ open # <<>>
         /\ UNCHANGED <<turn, pieces, turns, win, fresh, bs>>

\* The turn's done: the block still growing goes in, and the turn closes.
Done == /\ turn
        /\ log' = Flushed(log, open) /\ open' = <<>> /\ turn' = FALSE
        /\ cont' = FALSE /\ fresh' = TRUE
        /\ UNCHANGED <<pieces, steers, turns, win, bs>>

\* A window is sent the state (a window that reconnects starts again from it).
Sync == /\ win' = Shown
        /\ UNCHANGED <<turn, pieces, open, log, steers, turns, cont, fresh, bs>>

\* A window's link goes: it holds nothing until it is sent the state again.
Lose == /\ win' = <<>>
        /\ UNCHANGED <<turn, pieces, open, log, steers, turns, cont, fresh, bs>>

Next == Send \/ Text \/ End \/ Steer \/ Done \/ Sync \/ Lose

Spec == Init /\ [][Next]_vars

(* ---- the properties ---- *)

TypeOK == /\ turn \in BOOLEAN /\ pieces \in 0..MaxPieces /\ steers \in 0..MaxSteers /\ turns \in 0..MaxTurns
          /\ \A i \in 1..Len(log) : log[i].k \in {"ai", "person"}
          /\ \A i \in 1..Len(open) : open[i] \in 1..pieces
          /\ cont \in BOOLEAN /\ fresh \in BOOLEAN /\ Len(bs) = pieces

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

\* In entries t, an AI entry goes on the AI entry before it (persons' entries between) exactly when its first piece
\* began no block: its pieces follow that one's (EachPieceOnce), so it streamed into the block that one's last piece
\* did. A window that joins those draws each block as one text, and never two blocks as one.
OneTextPerBlockIn(t) ==
    LET ai == SelectSeq(t, LAMBDA e : e.k = "ai")
    IN /\ Len(ai) >= 1 => ~ai[1].on
       /\ \A n \in 2..Len(ai) : ai[n].on <=> ~bs[ai[n].ps[1]]
\* What every window is sent, and the stored transcript alone.
OneTextPerBlock == OneTextPerBlockIn(Shown) /\ OneTextPerBlockIn(log)

Safety == TypeOK /\ Placed /\ StoredPlaced /\ WindowPlaced /\ EachPieceOnce /\ OneTextPerBlock
=============================================================================
