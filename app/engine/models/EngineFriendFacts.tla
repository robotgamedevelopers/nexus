-------------------------- MODULE EngineFriendFacts --------------------------
(* What FriendFacts (app/engine/friend_facts.h) remembers of one session      *)
(* between two looks at it, so that friends read the truth: whether its turn  *)
(* has stopped answering (turn_stall.h, v1.0.80 src/server/turn_stall.h), and *)
(* how many of its drivers were started again to recover one that ended with  *)
(* work open (v1 Hub::noteRestart).                                           *)
(*                                                                            *)
(* The code's own state: turn, kids, alive, quiet (the tick of the last       *)
(* output, or of the turn's opening), unanswered (messages that came into the *)
(* turn since), untaken (when each message its harness has not taken in was   *)
(* written), owed (a driver ended with work open and none was started      *)
(* since) and restarts. Beside it, what happened, which the code does not     *)
(* keep: heardAt, came and cuts. The invariants compare the two.              *)
(*                                                                            *)
(* Fault, for the witnesses: "deaf" output does not start the watch again;    *)
(* "anystart" every start of a driver is counted as a recovery.               *)
EXTENDS Naturals, Sequences

CONSTANTS MaxClock, MaxMessages, MaxRestarts,
          Stall,     \* ticks of quiet that make a stall (kTurnStallMs)
          Enough,    \* messages unanswered that make one (kTurnStallMessages)
          Fault

VARIABLES turn, kids, alive, quiet, unanswered, untaken, owed, restarts, clock, heardAt, came, cuts

vars == <<turn, kids, alive, quiet, unanswered, untaken, owed, restarts, clock, heardAt, came, cuts>>

TypeOK == /\ turn \in BOOLEAN /\ kids \in 0..1 /\ alive \in BOOLEAN /\ owed \in BOOLEAN
          /\ quiet \in 0..MaxClock /\ clock \in 0..MaxClock /\ heardAt \in 0..MaxClock
          /\ unanswered \in 0..MaxMessages /\ came \in 0..MaxMessages
          /\ untaken \in Seq(0..MaxClock) /\ Len(untaken) <= MaxMessages
          /\ restarts \in 0..MaxRestarts /\ cuts \in 0..MaxRestarts

Init == /\ turn = FALSE /\ kids = 0 /\ alive = TRUE /\ quiet = 0 /\ unanswered = 0 /\ untaken = <<>> /\ owed = FALSE
        /\ restarts = 0 /\ clock = 0 /\ heardAt = 0 /\ came = 0 /\ cuts = 0

\* What friends read: stalled while the turn is open, quiet long enough with enough waiting in it; or its harness has
\* not taken in enough of what was written into it, the oldest long enough ago, whatever it says meanwhile.
Quiet == unanswered >= Enough /\ clock - quiet >= Stall
Held == Len(untaken) >= Enough /\ clock - untaken[1] >= Stall
Stalled == turn /\ (Quiet \/ Held)

Open == /\ alive /\ ~turn
        /\ turn' = TRUE /\ quiet' = clock /\ unanswered' = 0 /\ heardAt' = clock /\ came' = 0 /\ untaken' = <<>>
        /\ UNCHANGED <<kids, alive, owed, restarts, clock, cuts>>

Close == /\ turn /\ turn' = FALSE /\ quiet' = clock /\ unanswered' = 0 /\ heardAt' = clock /\ came' = 0 /\ untaken' = <<>>
         /\ UNCHANGED <<kids, alive, owed, restarts, clock, cuts>>

\* The driver says something of its own: text, a tool, a child's change.
Say == /\ turn
       /\ IF Fault = "deaf" THEN UNCHANGED <<quiet, unanswered>> ELSE quiet' = clock /\ unanswered' = 0
       /\ heardAt' = clock /\ came' = 0
       /\ UNCHANGED <<turn, kids, alive, untaken, owed, restarts, clock, cuts>>

Kids(n) == /\ alive /\ kids # n /\ kids' = n
           /\ quiet' = clock /\ unanswered' = 0 /\ heardAt' = clock /\ came' = 0
           /\ UNCHANGED <<turn, alive, untaken, owed, restarts, clock, cuts>>

\* A message comes into the running turn, taken in by its harness at once or not.
Message(taken) == /\ turn /\ came < MaxMessages /\ Len(untaken) < MaxMessages
           /\ untaken' = IF taken THEN untaken ELSE Append(untaken, clock)
           /\ unanswered' = unanswered + 1 /\ came' = came + 1
           /\ UNCHANGED <<turn, kids, alive, quiet, owed, restarts, clock, heardAt, cuts>>

\* Its harness takes in the oldest.
Take == /\ untaken # <<>> /\ untaken' = Tail(untaken)
        /\ UNCHANGED <<turn, kids, alive, quiet, unanswered, owed, restarts, clock, heardAt, came, cuts>>

\* The driver ends: by itself, or because nexus ended it, which is no crash to recover from.
Ends(itself) ==
    /\ alive /\ alive' = FALSE /\ turn' = FALSE /\ kids' = 0
    /\ owed' = (itself /\ (turn \/ kids > 0))
    /\ (itself /\ (turn \/ kids > 0)) => cuts < MaxRestarts
    /\ cuts' = IF itself /\ (turn \/ kids > 0) THEN cuts + 1 ELSE cuts
    /\ quiet' = clock /\ unanswered' = 0 /\ heardAt' = clock /\ came' = 0 /\ untaken' = <<>>
    /\ UNCHANGED <<restarts, clock>>

Start == /\ ~alive /\ alive' = TRUE /\ owed' = FALSE
         /\ LET counts == owed \/ Fault = "anystart"
            IN /\ counts => restarts < MaxRestarts
               /\ restarts' = IF counts THEN restarts + 1 ELSE restarts
         /\ UNCHANGED <<turn, kids, quiet, unanswered, untaken, clock, heardAt, came, cuts>>

Tick == /\ clock < MaxClock /\ clock' = clock + 1
        /\ UNCHANGED <<turn, kids, alive, quiet, unanswered, untaken, owed, restarts, heardAt, came, cuts>>

Next == Open \/ Close \/ Say \/ Take \/ (\E b \in BOOLEAN : Message(b)) \/ Start \/ Tick \/ (\E n \in 0..1 : Kids(n)) \/ (\E b \in BOOLEAN : Ends(b))

Spec == Init /\ [][Next]_vars

\* A quiet stall is said exactly of a turn that has been silent that long with that many messages in it since.
StallTruthful == (turn /\ Quiet) <=> (turn /\ came >= Enough /\ clock - heardAt >= Stall)

\* Every recovery counted is one: a driver started after one that ended with work open.
RestartsAreRecoveries == restarts + (IF owed THEN 1 ELSE 0) = cuts
=============================================================================
