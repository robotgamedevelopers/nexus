------------------------- MODULE UploadOrder --------------------------
EXTENDS Naturals, Sequences
CONSTANTS GoalBypasses, SendAfterStop, BlockAfterStop
VARIABLES active, waiting, submitted, delivered, queried, stopped, parked, frozen
vars == <<active, waiting, submitted, delivered, queried, stopped, parked, frozen>>
Init == /\ active = "prompt"
        /\ submitted = <<"prompt">>
        /\ waiting = <<>>
        /\ delivered = <<>>
        /\ queried = FALSE
        /\ stopped = FALSE
        /\ parked = ""
        /\ frozen = <<>>

Blocked == active # "" \/ (BlockAfterStop /\ parked # "")
Enter(c) ==
    /\ ~stopped
    /\ Len(submitted) < 4
    /\ submitted' = Append(submitted, c)
    /\ IF GoalBypasses /\ c = "goal"
       THEN /\ delivered' = Append(delivered, c)
            /\ waiting' = waiting
       ELSE /\ waiting' = Append(waiting, c)
            /\ delivered' = delivered
    /\ UNCHANGED <<active, queried, stopped, parked, frozen>>

Query == /\ ~queried
         /\ queried' = TRUE
         /\ UNCHANGED <<active, waiting, submitted, delivered, stopped, parked, frozen>>

Finish == /\ active # ""
          /\ delivered' = Append(delivered, active)
          /\ active' = ""
          /\ UNCHANGED <<waiting, submitted, queried, stopped, parked, frozen>>

Drain == /\ active = ""
         /\ waiting # <<>>
         /\ waiting' = Tail(waiting)
         /\ IF Head(waiting) = "goal"
            THEN /\ active' = Head(waiting)
                 /\ delivered' = delivered
            ELSE /\ active' = ""
                 /\ delivered' = Append(delivered, Head(waiting))
         /\ UNCHANGED <<submitted, queried, stopped, parked, frozen>>

Stop == /\ ~stopped
        /\ stopped' = TRUE
        /\ frozen' = delivered
        /\ waiting' = <<>>
        /\ parked' = active
        /\ active' = ""
        /\ UNCHANGED <<submitted, delivered, queried>>

Fresh == /\ stopped /\ ~Blocked /\ Len(delivered) < 5
         /\ delivered' = Append(delivered, "fresh")
         /\ UNCHANGED <<active, waiting, submitted, queried, stopped, parked, frozen>>

Return == /\ parked # ""
          /\ delivered' = IF SendAfterStop THEN Append(delivered, parked) ELSE delivered
          /\ parked' = ""
          /\ UNCHANGED <<active, waiting, submitted, queried, stopped, frozen>>

Next == Stop \/ Query \/ Finish \/ Drain \/ Fresh \/ Return
        \/ (\E c \in {"goal", "setting", "clear"} : Enter(c))
        \/ (stopped /\ parked = "" /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
NoLateSend == stopped => waiting = <<>> /\ active = "" /\
              delivered = frozen \o [i \in 1..(Len(delivered) - Len(frozen)) |-> "fresh"]
ReadyAfterStop == stopped => ~Blocked
InOrder == ~stopped => submitted = delivered \o (IF active = "" THEN <<>> ELSE <<active>>) \o waiting
=======================================================================
