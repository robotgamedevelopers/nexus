------------------------- MODULE UploadOrder --------------------------
\* FrameHost::deliver and finishUpload. The first prompt is uploading.
\* A goal with ready files starts a second upload when it reaches the front.
EXTENDS Naturals, Sequences
CONSTANT GoalBypasses
VARIABLES active, waiting, submitted, delivered, queried
vars == <<active, waiting, submitted, delivered, queried>>
Init == /\ active = "prompt"
        /\ submitted = <<"prompt">>
        /\ waiting = <<>>
        /\ delivered = <<>>
        /\ queried = FALSE

Enter(c) ==
    /\ Len(submitted) < 4
    /\ submitted' = Append(submitted, c)
    /\ IF GoalBypasses /\ c = "goal"
       THEN /\ delivered' = Append(delivered, c)
            /\ waiting' = waiting
       ELSE /\ waiting' = Append(waiting, c)
            /\ delivered' = delivered
    /\ UNCHANGED <<active, queried>>

Query == /\ ~queried
         /\ queried' = TRUE
         /\ UNCHANGED <<active, waiting, submitted, delivered>>

Finish == /\ active # ""
          /\ delivered' = Append(delivered, active)
          /\ active' = ""
          /\ UNCHANGED <<waiting, submitted, queried>>

Drain == /\ active = ""
         /\ waiting # <<>>
         /\ waiting' = Tail(waiting)
         /\ IF Head(waiting) = "goal"
            THEN /\ active' = Head(waiting)
                 /\ delivered' = delivered
            ELSE /\ active' = ""
                 /\ delivered' = Append(delivered, Head(waiting))
         /\ UNCHANGED <<submitted, queried>>

Next == Query \/ Finish \/ Drain \/ (\E c \in {"goal", "setting", "clear"} : Enter(c))
        \/ (Len(submitted) = 4 /\ active = "" /\ waiting = <<>> /\ UNCHANGED vars)
Spec == Init /\ [][Next]_vars
InOrder == submitted = delivered \o (IF active = "" THEN <<>> ELSE <<active>>) \o waiting
=======================================================================
