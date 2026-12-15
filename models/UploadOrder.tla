------------------------- MODULE UploadOrder --------------------------
\* FrameHost::deliver and finishUpload. The first prompt is uploading.
\* A goal with ready files starts a second upload when it reaches the front.
EXTENDS Naturals, Sequences
CONSTANTS GoalBypasses, SendAfterStop
VARIABLES active, waiting, submitted, delivered, queried, stopped
vars == <<active, waiting, submitted, delivered, queried, stopped>>
Init == /\ active = "prompt"
        /\ submitted = <<"prompt">>
        /\ waiting = <<>>
        /\ delivered = <<>>
        /\ queried = FALSE
        /\ stopped = FALSE

Enter(c) ==
    /\ ~stopped
    /\ Len(submitted) < 4
    /\ submitted' = Append(submitted, c)
    /\ IF GoalBypasses /\ c = "goal"
       THEN /\ delivered' = Append(delivered, c)
            /\ waiting' = waiting
       ELSE /\ waiting' = Append(waiting, c)
            /\ delivered' = delivered
    /\ UNCHANGED <<active, queried, stopped>>

Query == /\ ~queried
         /\ queried' = TRUE
         /\ UNCHANGED <<active, waiting, submitted, delivered, stopped>>

Finish == /\ active # ""
          /\ delivered' = IF stopped /\ ~SendAfterStop THEN delivered ELSE Append(delivered, active)
          /\ active' = ""
          /\ UNCHANGED <<waiting, submitted, queried, stopped>>

Drain == /\ active = ""
         /\ waiting # <<>>
         /\ waiting' = Tail(waiting)
         /\ IF Head(waiting) = "goal"
            THEN /\ active' = Head(waiting)
                 /\ delivered' = delivered
            ELSE /\ active' = ""
                 /\ delivered' = Append(delivered, Head(waiting))
         /\ UNCHANGED <<submitted, queried, stopped>>

\* Failure of the initial upload restores that prompt locally. It must not
\* consume the next command or block the rest of the queue.
FailFirst == /\ ~stopped /\ active = "prompt"
             /\ active' = ""
             /\ submitted' = Tail(submitted)
             /\ UNCHANGED <<waiting, delivered, queried, stopped>>

StopWith(remaining) ==
        /\ ~stopped
        /\ stopped' = TRUE
        /\ waiting' = remaining
        /\ submitted' = delivered
        /\ UNCHANGED <<active, delivered, queried>>

Stop == StopWith(<<>>)
KeepQueue == StopWith(waiting)

Next == Stop \/ FailFirst \/ Query \/ Finish \/ Drain \/ (\E c \in {"goal", "setting", "clear"} : Enter(c))
        \/ ((stopped \/ Len(submitted) = 4) /\ active = "" /\ waiting = <<>> /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
NoLateSend == stopped => delivered = submitted /\ waiting = <<>>
InOrder == ~stopped => submitted = delivered \o (IF active = "" THEN <<>> ELSE <<active>>) \o waiting
=======================================================================
