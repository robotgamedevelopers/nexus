----------------------------- MODULE AppLinkHeard -----------------------------
(* When the window counts its server as lost by silence (app/sync/link_heard.h *)
(* LinkHeard, WindowSync::ask_heard, and the server's answer to a blob it does *)
(* not have). The server says nothing while nothing changes; the window, which *)
(* reads the link only when it draws a frame, counts at most Gap of the        *)
(* silence between two frames, asks at Ask, and counts on from there. Lost at  *)
(* Quiet units. Time goes in units. A running server answers a question within *)
(* Reply of them (the guard of Time); and the window's own side may pause,     *)
(* the question with it, once before the answer is on its way (Pause): core's  *)
(* next step after a pause passes the question on.                             *)
EXTENDS Naturals

CONSTANTS Ask, Quiet, Gap, Reply, Max,
          Fault    \* "none"; "noask": nothing is asked; "wholegap": all of a pause counts; "patient": an open
                   \* question's silence does not

VARIABLES
    alive,      \* the server runs
    inbox,      \* a question waits for it
    waited,     \* for how long, while it runs
    paused,     \* the window's side has paused since that question was asked
    out,        \* something it said waits for the window's next frame
    gap,        \* since the last frame
    silent,     \* the silence counted
    asked,      \* a question is open
    lost,       \* what the last frame found
    well,       \* the server has run ever since the window last heard it
    dead        \* the frames in a row, each after time passed, that a server not running left with nothing to read

vars == <<alive, inbox, waited, paused, out, gap, silent, asked, lost, well, dead>>

Up(n) == IF n < Max THEN n + 1 ELSE Max
Min(a, b) == IF a < b THEN a ELSE b

Init == /\ alive = TRUE /\ inbox = FALSE /\ waited = 0 /\ paused = FALSE /\ out = FALSE /\ gap = 0 /\ silent = 0
        /\ asked = FALSE /\ lost = FALSE /\ well = TRUE /\ dead = 0

Time ==
    /\ ~(alive /\ inbox /\ waited >= Reply)
    /\ gap' = Up(gap) /\ waited' = IF alive /\ inbox THEN Up(waited) ELSE 0
    /\ UNCHANGED <<alive, inbox, paused, out, silent, asked, lost, well, dead>>

Pause ==
    /\ ~(alive /\ inbox /\ paused)
    /\ gap' = Max /\ paused' = inbox
    /\ UNCHANGED <<alive, inbox, waited, out, silent, asked, lost, well, dead>>

\* The window draws a frame: it reads the link, asks if it must, and judges.
Frame ==
    LET counts == IF Fault = "wholegap" THEN gap
                  ELSE IF Fault = "patient" /\ asked THEN 0 ELSE Min(gap, Gap)
        s == IF out THEN 0 ELSE Min(silent + counts, Quiet)
        asks == ~out /\ ~asked /\ s >= Ask /\ Fault # "noask"
    IN /\ silent' = IF asks THEN Ask ELSE s
       /\ asked' = (~out /\ (asked \/ asks)) /\ lost' = (silent' >= Quiet)
       /\ inbox' = (inbox \/ asks) /\ out' = FALSE /\ gap' = 0
       /\ well' = IF out THEN alive ELSE well
       /\ dead' = IF alive \/ out THEN 0 ELSE IF gap > 0 THEN Up(dead) ELSE dead
       /\ UNCHANGED <<alive, waited, paused>>

\* The server's turn: it answers what waits, and may have something of its own to say.
Serve(says) ==
    /\ alive /\ (says \/ inbox)
    /\ out' = TRUE /\ inbox' = FALSE /\ waited' = 0 /\ paused' = FALSE
    /\ UNCHANGED <<alive, gap, silent, asked, lost, well, dead>>

Die == alive /\ alive' = FALSE /\ well' = FALSE /\ waited' = 0
       /\ UNCHANGED <<inbox, paused, out, gap, silent, asked, lost, dead>>
\* It was stuck, and it goes on where it was.
GoOn == ~alive /\ alive' = TRUE /\ dead' = 0 /\ UNCHANGED <<inbox, waited, paused, out, gap, silent, asked, lost, well>>

Next == Time \/ Pause \/ Frame \/ (\E s \in BOOLEAN : Serve(s)) \/ Die \/ GoOn
Spec == Init /\ [][Next]_vars

TypeOK == /\ alive \in BOOLEAN /\ inbox \in BOOLEAN /\ paused \in BOOLEAN /\ out \in BOOLEAN /\ asked \in BOOLEAN
          /\ lost \in BOOLEAN /\ well \in BOOLEAN /\ gap \in 0..Max /\ silent \in 0..Quiet /\ waited \in 0..Max
          /\ dead \in 0..Max
\* A server that runs is never taken for lost, however long it had nothing to say or the window was paused.
NeverFalse == lost => ~well
\* One that stopped is found: by the frame that makes Quiet of them, each a unit or more after the last.
Found == dead >= Quiet => lost
=============================================================================
