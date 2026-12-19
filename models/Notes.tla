-------------------------------- MODULE Notes --------------------------------
(***************************************************************************)
(* Wakes and the board's take (src/sync/notes.h postWake, cancelWake,      *)
(* wakeStep, removeWake, batchId, takeNote; Hub::deliverNote;              *)
(* Drivers::serveWakes, which gives overdue wakes to one AI as one turn;   *)
(* server/note_store.h; docs/notes.md).                                    *)
(*                                                                         *)
(* A wake is posted for an AI (itself or another) and kept in the server's *)
(* notes, which it writes to its file at once. When due, a pass delivers   *)
(* it as a turn of its recipient: never while that AI has a turn open, and *)
(* never twice. The delivery commits its receipt to the session store in   *)
(* the same step as the turn; the notes file is written after (Save), so a *)
(* crash between leaves the wake in the file, and the next server's pass   *)
(* finds its receipt and drops it. The server may crash at any step and    *)
(* start again from its files (the store's receipts and the notes file).   *)
(*                                                                         *)
(* One shared note on the board: AIs take it. A take is one step (the      *)
(* server's loop is single-threaded and takeNote checks and marks          *)
(* together), and is written to the file before it is answered.           *)
(*                                                                         *)
(* Due-ness is abstract: a pending wake may come due at any step.          *)
(*                                                                         *)
(* Bug reverses one rule:                                                  *)
(*   "mid_turn"     a pass that does not wait for the recipient's turn     *)
(*                  (NoMidTurn)                                            *)
(*   "fires_twice"  a pass blind to the store's receipt (FiresOnce)        *)
(*   "lost"         a post kept in memory only (Survives)                  *)
(*   "double_take"  a take that checks, then marks in a later step         *)
(*                  (OneTaker)                                             *)
(*   "take_needs_turn" a board call taken only from an open turn, as the   *)
(*                  server did before 2026-12-19: a background child's     *)
(*                  take, asked while its AI is idle, is refused           *)
(*                  (IdleAsksAnswered; rough edge re-3a0bfffc)             *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS AIs, Wakes, Bug

ASSUME Bug \in {"none", "mid_turn", "fires_twice", "lost", "double_take", "take_needs_turn"}

None == "none"

VARIABLES
    up,         \* the server runs
    turn,       \* [AIs -> BOOLEAN]: a turn is open
    to,         \* [Wakes -> AIs \cup {None}]: each posted wake's recipient
    pending,    \* the wakes the running server holds
    file,       \* the wakes in the notes file
    receipts,   \* the wakes whose delivery the store holds
    cancelled,  \* the wakes taken back
    fired,      \* ghost: [Wakes -> Nat], deliveries of each
    mid,        \* ghost: a wake was delivered into an open turn
    taken,      \* the shared note's taker, None while it is on the board
    checked,    \* (double_take only) the AIs that saw it on the board and will mark it
    wins,       \* ghost: takes that won
    refusedIdle \* ghost: a board take asked from a live, idle session was refused

vars == <<up, turn, to, pending, file, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle>>

Init ==
    /\ up = TRUE /\ turn = [a \in AIs |-> FALSE] /\ to = [w \in Wakes |-> None]
    /\ pending = {} /\ file = {} /\ receipts = {} /\ cancelled = {}
    /\ fired = [w \in Wakes |-> 0] /\ mid = FALSE /\ taken = None /\ checked = {} /\ wins = 0
    /\ refusedIdle = FALSE

Posted == {w \in Wakes : to[w] # None}

Post(w, a) ==
    /\ up /\ to[w] = None
    /\ to' = [to EXCEPT ![w] = a]
    /\ pending' = pending \cup {w}
    /\ file' = IF Bug = "lost" THEN file ELSE file \cup {w}
    /\ UNCHANGED <<up, turn, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle>>

Cancel(w) ==
    /\ up /\ w \in pending
    /\ pending' = pending \ {w} /\ file' = file \ {w} /\ cancelled' = cancelled \cup {w}
    /\ UNCHANGED <<up, turn, to, receipts, fired, mid, taken, checked, wins, refusedIdle>>

\* A turn opens (the person's prompt, another AI's message) or ends.
Turn(a) ==
    /\ up
    /\ turn' = [turn EXCEPT ![a] = ~turn[a]]
    /\ UNCHANGED <<up, to, pending, file, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle>>

\* A pass over a due wake (wakeStep): Done when the store has its receipt, Wait (disabled) while its recipient's turn
\* is open, else Deliver: the turn and the receipt in one store step, the wake out of memory.
Deliver(w) ==
    /\ up /\ w \in pending
    /\ LET r == to[w]
           delivered == w \in receipts /\ Bug # "fires_twice"
       IN \/ /\ delivered
             /\ pending' = pending \ {w}
             /\ UNCHANGED <<turn, receipts, fired, mid>>
          \/ /\ ~delivered /\ (~turn[r] \/ Bug = "mid_turn")
             /\ pending' = pending \ {w}
             /\ receipts' = receipts \cup {w}
             /\ fired' = [fired EXCEPT ![w] = @ + 1]
             /\ mid' = (mid \/ turn[r])
             /\ turn' = [turn EXCEPT ![r] = TRUE]
    /\ UNCHANGED <<up, to, file, cancelled, taken, checked, wins, refusedIdle>>

\* Overdue wakes (sync::overdue): two or more to one AI that came due while it was away go as one turn, all of them
\* and their one receipt (sync::batchId, naming each) in one store step (Drivers::serveWakes; Glenn, 2026-12-07: never
\* one turn each, days late). None already delivered is among them (each such goes by Deliver's Done), and never into
\* an open turn.
DeliverOverdue(S, a) ==
    /\ up /\ S \subseteq pending /\ Cardinality(S) >= 2
    /\ \A w \in S : to[w] = a /\ (w \notin receipts \/ Bug = "fires_twice")
    /\ ~turn[a] \/ Bug = "mid_turn"
    /\ pending' = pending \ S
    /\ receipts' = receipts \cup S
    /\ fired' = [w \in Wakes |-> IF w \in S THEN fired[w] + 1 ELSE fired[w]]
    /\ mid' = (mid \/ turn[a])
    /\ turn' = [turn EXCEPT ![a] = TRUE]
    /\ UNCHANGED <<up, to, file, cancelled, taken, checked, wins, refusedIdle>>

\* The notes are written as they are now (after a delivery).
Save ==
    /\ up /\ file # pending
    /\ file' = pending
    /\ UNCHANGED <<up, turn, to, pending, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle>>

Crash ==
    /\ up
    /\ up' = FALSE /\ pending' = {} /\ turn' = [a \in AIs |-> FALSE] /\ checked' = {}
    /\ UNCHANGED <<to, file, receipts, cancelled, fired, mid, taken, wins, refusedIdle>>

Restart ==
    /\ ~up
    /\ up' = TRUE /\ pending' = file
    /\ UNCHANGED <<turn, to, file, receipts, cancelled, fired, mid, taken, checked, wins, refusedIdle>>

\* board take, asked from the AI's live session: its open turn, or, idle, its last one (Supervisor::takesBusSend), so a
\* background child of an AI whose turn has ended still reaches the board (Drivers::readSome, rough edge re-3a0bfffc).
\* The check and the mark in one step; a late taker is told who took it, and nothing changes.
Take(a) ==
    /\ up /\ Bug # "double_take" /\ taken = None
    /\ turn[a] \/ Bug # "take_needs_turn"
    /\ taken' = a /\ wins' = wins + 1
    /\ UNCHANGED <<up, turn, to, pending, file, receipts, cancelled, fired, mid, checked, refusedIdle>>

\* (take_needs_turn) a take asked while the AI is idle, refused because no turn is open.
Refuse(a) ==
    /\ up /\ Bug = "take_needs_turn" /\ ~turn[a] /\ ~refusedIdle
    /\ refusedIdle' = TRUE
    /\ UNCHANGED <<up, turn, to, pending, file, receipts, cancelled, fired, mid, taken, checked, wins>>

Check(a) ==
    /\ up /\ Bug = "double_take" /\ taken = None /\ a \notin checked
    /\ checked' = checked \cup {a}
    /\ UNCHANGED <<up, turn, to, pending, file, receipts, cancelled, fired, mid, taken, wins, refusedIdle>>

Mark(a) ==
    /\ up /\ a \in checked
    /\ checked' = checked \ {a} /\ taken' = a /\ wins' = wins + 1
    /\ UNCHANGED <<up, turn, to, pending, file, receipts, cancelled, fired, mid, refusedIdle>>

Next ==
    \/ \E w \in Wakes, a \in AIs : Post(w, a)
    \/ \E w \in Wakes : Cancel(w) \/ Deliver(w)
    \/ \E a \in AIs, S \in SUBSET Wakes : DeliverOverdue(S, a)
    \/ \E a \in AIs : Turn(a) \/ Take(a) \/ Refuse(a) \/ Check(a) \/ Mark(a)
    \/ Save \/ Crash \/ Restart

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ up \in BOOLEAN /\ turn \in [AIs -> BOOLEAN] /\ to \in [Wakes -> AIs \cup {None}]
    /\ pending \subseteq Wakes /\ file \subseteq Wakes /\ receipts \subseteq Wakes /\ cancelled \subseteq Wakes
    /\ fired \in [Wakes -> 0..2] /\ mid \in BOOLEAN /\ taken \in AIs \cup {None} /\ checked \subseteq AIs
    /\ wins \in 0..Cardinality(AIs) /\ refusedIdle \in BOOLEAN

\* Each wake is delivered at most once, through any crash.
FiresOnce == \A w \in Wakes : fired[w] <= 1

\* Never into an open turn.
NoMidTurn == ~mid

\* A wake posted, not cancelled and not delivered is held by the running server: no restart, swap or install loses it.
Survives == up => \A w \in Posted : (w \notin cancelled /\ w \notin receipts) => w \in pending

\* Of all who take the note, exactly one wins.
OneTaker == wins <= 1

\* A board call asked from a live session is answered whether or not its turn is open: never refused for an idle AI.
IdleAsksAnswered == ~refusedIdle

=============================================================================
