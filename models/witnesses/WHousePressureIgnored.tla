----------------------- MODULE WHousePressureIgnored -----------------------
\* Reversed witness: runs come on the timer and when asked, never because a disk is low, and nothing makes the timer
\* come. PressureAnswered must reject it: a low disk waits for ever.
EXTENDS MCHousekeeping

TimerOnly(r, b) == r # "pressure" /\ Start(r, b)

BrokenSpec == Init /\ [][NextWith(Scan, Claim, TimerOnly)]_vars
    /\ WF_vars(\E b \in BOOLEAN : TimerOnly("pressure", b))
    /\ WF_vars(Scan) /\ WF_vars(\E d \in Dirs : Claim(d)) /\ WF_vars(Finish)
=============================================================================
