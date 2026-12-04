----------------------------- MODULE Compaction -----------------------------
(***************************************************************************)
(* The compaction bubble (Glenn, 2026-12-01: "Can we have compacting as a *)
(* green bubble?"; docs/compaction.md). An AI's harness compacts its      *)
(* context: the driver writes a start and an end (docs/driver-protocol.md *)
(* "Compaction"). The supervisor (src/server/supervisor.h) holds whether  *)
(* the session compacts now in memory (Supervisor::compacting, the hub's  *)
(* SessionView::compacting): the window draws one "Compacting…" bubble    *)
(* while it does. An end that is ok stores one entry marked compaction,   *)
(* which the window draws in that bubble's place as "Compacted"; a failed *)
(* end is logged and stores nothing. A compaction whose turn, driver or   *)
(* server ends first is cleared, never left standing.                     *)
(*                                                                         *)
(* The transcript is counted, not listed: `run` is the number of          *)
(* compaction entries at its tail with nothing after them, and            *)
(* `gathering` says the AI's text of the open turn is still growing (in   *)
(* memory, drawn after the stored transcript).                            *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness (none for the spec):  *)
(*   noclear_done  the turn's done leaves the compaction open (NeverStuck) *)
(*   noclear_exit  the driver's exit leaves it open (NeverStuck)           *)
(*   twice         a second start opens a second compaction (AtMostOne)    *)
(*   startentry    the start stores an entry too (OneEntryPerCompaction)   *)
(*   failentry     a failed end stores an entry (OneEntryPerCompaction)    *)
(*   stack         the window draws each compaction of a run and the      *)
(*                 running one beside them, stacked (OneBubble)            *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS MaxStarts,    \* compaction starts, in all
          MaxEnds,      \* compaction ends, in all
          MaxTurns,     \* turns, in all
          MaxExits,     \* driver exits, in all
          MaxRestarts,  \* server restarts, in all
          Fault

VARIABLES alive,      \* the session's driver runs
          turn,       \* a turn is open
          gathering,  \* the AI's text of the open turn is growing, not yet stored
          open,       \* compactions open now (the code's compacting: 0 or 1)
          openedIn,   \* the epoch the open compaction started in
          epoch,      \* turns, driver lives and server lives ended so far: what a compaction runs inside
          entries,    \* compaction entries stored
          oks,        \* compaction ends reported ok
          run,        \* compaction entries at the transcript's tail, nothing after them
          starts, ends, turns, exits, restarts

vars == <<alive, turn, gathering, open, openedIn, epoch, entries, oks, run, starts, ends, turns, exits, restarts>>

Init == /\ alive = FALSE /\ turn = FALSE /\ gathering = FALSE /\ open = 0 /\ openedIn = 0 /\ epoch = 0
        /\ entries = 0 /\ oks = 0 /\ run = 0 /\ starts = 0 /\ ends = 0 /\ turns = 0 /\ exits = 0 /\ restarts = 0

\* The person's prompt opens a turn, starting the driver if it is not running: the prompt's entry ends any run.
Send == /\ ~turn /\ turns < MaxTurns
        /\ turns' = turns + 1 /\ turn' = TRUE /\ alive' = TRUE /\ run' = 0
        /\ UNCHANGED <<gathering, open, openedIn, epoch, entries, oks, starts, ends, exits, restarts>>

\* The AI's text streams in: it grows, in memory.
Text == /\ turn /\ alive
        /\ gathering' = TRUE
        /\ UNCHANGED <<alive, turn, open, openedIn, epoch, entries, oks, run, starts, ends, turns, exits, restarts>>

\* The harness starts compacting, in a turn or between turns (Claude Code compacts an idle conversation too). A start
\* while one is open is the same compaction.
Start == /\ alive /\ starts < MaxStarts
         /\ starts' = starts + 1
         /\ open' = IF Fault = "twice" THEN open + 1 ELSE 1
         /\ openedIn' = IF open = 0 THEN epoch ELSE openedIn
         /\ IF Fault = "startentry"
            THEN entries' = entries + 1 /\ run' = (IF gathering THEN 1 ELSE run + 1) /\ gathering' = FALSE
            ELSE UNCHANGED <<entries, run, gathering>>
         /\ UNCHANGED <<alive, turn, epoch, oks, ends, turns, exits, restarts>>

\* The compaction ends, ok: the AI's text gathered before it goes in first, then its one entry.
EndOk == /\ alive /\ ends < MaxEnds
         /\ ends' = ends + 1 /\ open' = 0 /\ oks' = oks + 1 /\ entries' = entries + 1
         /\ run' = (IF gathering THEN 1 ELSE run + 1) /\ gathering' = FALSE
         /\ UNCHANGED <<alive, turn, openedIn, epoch, starts, turns, exits, restarts>>

\* The compaction ends, failed: logged, nothing stored.
EndFailed == /\ alive /\ ends < MaxEnds
             /\ ends' = ends + 1 /\ open' = 0
             /\ IF Fault = "failentry"
                THEN entries' = entries + 1 /\ run' = (IF gathering THEN 1 ELSE run + 1) /\ gathering' = FALSE
                ELSE UNCHANGED <<entries, run, gathering>>
             /\ UNCHANGED <<alive, turn, openedIn, epoch, oks, starts, turns, exits, restarts>>

\* The turn's done: the text gathered goes in (ending any run), and a compaction still open is cleared.
Done == /\ turn /\ alive
        /\ turn' = FALSE /\ epoch' = epoch + 1 /\ gathering' = FALSE
        /\ run' = IF gathering THEN 0 ELSE run
        /\ open' = IF Fault = "noclear_done" THEN open ELSE 0
        /\ UNCHANGED <<alive, openedIn, entries, oks, starts, ends, turns, exits, restarts>>

\* The driver exits: a compaction open is cleared. What the exit says may stand after the run, or nothing.
Exit == /\ alive /\ exits < MaxExits
        /\ exits' = exits + 1 /\ alive' = FALSE /\ turn' = FALSE /\ epoch' = epoch + 1 /\ gathering' = FALSE
        /\ run' \in {0, run}
        /\ open' = IF Fault = "noclear_exit" THEN open ELSE 0
        /\ UNCHANGED <<openedIn, entries, oks, starts, ends, turns, restarts>>

\* The server stops and starts again: what it held in memory is gone, the open compaction with it.
Restart == /\ restarts < MaxRestarts
           /\ restarts' = restarts + 1 /\ alive' = FALSE /\ turn' = FALSE /\ epoch' = epoch + 1
           /\ gathering' = FALSE /\ open' = 0 /\ run' \in {0, run}
           /\ UNCHANGED <<openedIn, entries, oks, starts, ends, turns, exits>>

Next == Send \/ Text \/ Start \/ EndOk \/ EndFailed \/ Done \/ Exit \/ Restart

Spec == Init /\ [][Next]_vars

(* ---- the properties ---- *)

TypeOK == /\ alive \in BOOLEAN /\ turn \in BOOLEAN /\ gathering \in BOOLEAN
          /\ open \in Nat /\ entries \in Nat /\ oks \in Nat /\ run \in Nat

\* At most one compaction open per session.
AtMostOne == open <= 1

\* A compaction open runs inside the turn, the driver and the server it started in: its end or the end of any of them
\* clears it, so "Compacting…" never stands after them.
NeverStuck == open > 0 => alive /\ openedIn = epoch

\* Exactly one transcript entry per compaction that ended ok, and none for a start or a failed end.
OneEntryPerCompaction == entries = oks

\* The bubbles at the transcript's foot (the window, src/view.cpp): a run of compaction entries is one bubble; the
\* running compaction is drawn in it when it is the last thing shown, else as one bubble of its own. With the AI's text
\* growing after the run, the running one stands below that text.
FootBubbles == IF Fault = "stack" THEN run + (IF open > 0 THEN 1 ELSE 0)
               ELSE IF gathering THEN (IF open > 0 THEN 1 ELSE 0)
               ELSE (IF run > 0 THEN 1 ELSE 0) + (IF open > 0 /\ run = 0 THEN 1 ELSE 0)
OneBubble == FootBubbles <= 1

Safety == TypeOK /\ AtMostOne /\ NeverStuck /\ OneEntryPerCompaction /\ OneBubble
=============================================================================
