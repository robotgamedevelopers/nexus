------------------------ MODULE DriverRecovery ------------------------
(* The durable prefix is initially growing on turn 1. On the first reboot
   it belongs in exactly one transcript entry on turn 1. A second reboot
   must leave that entry and the waiting prompt alone. *)
EXTENDS Naturals, Sequences, DriverRecoveryData
VARIABLES cursor, state

Init == /\ cursor = 1
        /\ state = [openTurn |-> 1, growing |-> 1, queueSize |-> 1, owners |-> <<>>]

Reboot == /\ cursor < Len(Trace)
          /\ cursor' = cursor + 1
          /\ state' = IF state.openTurn = 0 THEN state
                      ELSE [state EXCEPT !.openTurn = 0,
                                         !.growing = 0,
                                         !.owners = Append(@, state.openTurn)]

MatchesRecovery == Len(Trace) = 3 /\ state = Trace[cursor]
=======================================================================
