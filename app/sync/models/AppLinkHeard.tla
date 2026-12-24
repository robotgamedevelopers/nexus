----------------------------- MODULE AppLinkHeard -----------------------------
(* When the window counts its server as lost by silence (app/sync/link_heard.h *)
(* LinkHeard, WindowSync::ask_heard, and the server's answer to a blob it does *)
(* not have). The server says nothing while nothing changes; the window, which *)
(* reads the link only when it draws a frame, asks after Ask units without a   *)
(* word, and counts the silence from its question. Lost at Quiet units.        *)
(* Time goes in units; a running server answers a question within Reply of     *)
(* them (the guard of Time), and Reply < Quiet - Ask.                          *)
EXTENDS Naturals

CONSTANTS Ask, Quiet, Reply, Max,
          Fault    \* "none"; "silence": the silence itself counts, asked or not; "noask": and nothing is asked

None == Max + 1

VARIABLES
    alive,      \* the server runs
    inbox,      \* a question waits for it
    waited,     \* for how long, while it runs
    out,        \* something it said waits for the window's next frame
    heard,      \* since the frame that last read something
    asked,      \* since the question that is open, None without one
    lost,       \* what the last frame found
    well,       \* the server has run ever since the window last heard it
    late,       \* time has passed since the last frame
    dead        \* the frames in a row, each after time passed, that a server not running left with nothing to read

vars == <<alive, inbox, waited, out, heard, asked, lost, well, late, dead>>

Up(n) == IF n < Max THEN n + 1 ELSE Max
Min(a, b) == IF a < b THEN a ELSE b

Init == /\ alive = TRUE /\ inbox = FALSE /\ waited = 0 /\ out = FALSE /\ heard = 0 /\ asked = None
        /\ lost = FALSE /\ well = TRUE /\ late = FALSE /\ dead = 0

Time ==
    /\ ~(alive /\ inbox /\ waited >= Reply)
    /\ heard' = Up(heard) /\ asked' = IF asked = None THEN None ELSE Up(asked)
    /\ waited' = IF alive /\ inbox THEN Up(waited) ELSE 0
    /\ late' = TRUE
    /\ UNCHANGED <<alive, inbox, out, lost, well, dead>>

Ago(h, a) == IF Fault # "none" THEN h ELSE IF a # None THEN Ask + a ELSE Min(h, Ask)

\* The window draws a frame: it reads the link, asks if it must, and judges.
Frame ==
    LET asks == ~out /\ asked = None /\ heard >= Ask /\ Fault # "noask"
        h == IF out THEN 0 ELSE heard
        a == IF out THEN None ELSE IF asks THEN 0 ELSE asked
    IN /\ heard' = h /\ asked' = a /\ lost' = (Ago(h, a) >= Quiet)
       /\ inbox' = (inbox \/ asks) /\ out' = FALSE
       /\ well' = IF out THEN alive ELSE well
       /\ dead' = IF alive \/ out THEN 0 ELSE IF late THEN Up(dead) ELSE dead
       /\ late' = FALSE
       /\ UNCHANGED <<alive, waited>>

\* The server's turn: it answers what waits, and may have something of its own to say.
Serve(says) ==
    /\ alive /\ (says \/ inbox)
    /\ out' = TRUE /\ inbox' = FALSE /\ waited' = 0
    /\ UNCHANGED <<alive, heard, asked, lost, well, late, dead>>

Die == alive /\ alive' = FALSE /\ well' = FALSE /\ waited' = 0 /\ UNCHANGED <<inbox, out, heard, asked, lost, late, dead>>
\* It was stuck, or its network was down, and it goes on where it was.
GoOn == ~alive /\ alive' = TRUE /\ dead' = 0 /\ UNCHANGED <<inbox, waited, out, heard, asked, lost, well, late>>

Next == Time \/ Frame \/ (\E s \in BOOLEAN : Serve(s)) \/ Die \/ GoOn
Spec == Init /\ [][Next]_vars

TypeOK == /\ alive \in BOOLEAN /\ inbox \in BOOLEAN /\ out \in BOOLEAN /\ lost \in BOOLEAN /\ well \in BOOLEAN
          /\ heard \in 0..Max /\ asked \in 0..None /\ waited \in 0..Max /\ dead \in 0..Max
\* A server that runs is never taken for lost, however long it had nothing to say or the window drew nothing.
NeverFalse == lost => ~well
\* One that stopped is found: within Quiet units of a window that draws.
Found == dead > Quiet => lost
=============================================================================
