------------------------------ MODULE StartDefinition ------------------------------
\* Row 1.16: a driver's start waits for its AI's definition (app/drivers/sessions.cpp start_driver,
\* take_wanted_definitions, definition_landed, blank_slate, drain_queue_internal), one session.
\* wait: none, wanted (a start asked, not yet taken by the engine's loop), loading (its read is out). A landing is good
\* for one start. The person's prompts given meanwhile wait in the queue. CommittedLoad.tla has the read itself and that
\* a superseded read never lands; here a landing may come at any time after it was asked, wanted or not any more.
EXTENDS Naturals

CONSTANTS MaxPrompts, MaxStarts, Fault

VARIABLES wait, alive, down, stopped, turn, q, given, sent, dropped, spawns, oks

vars == <<wait, alive, down, stopped, turn, q, given, sent, dropped, spawns, oks>>

Init ==
    /\ wait = "none" /\ alive = FALSE /\ down = FALSE /\ stopped = FALSE /\ turn = FALSE
    /\ q = 0 /\ given = 0 /\ sent = 0 /\ dropped = 0 /\ spawns = 0 /\ oks = 0

Asked(w) == IF w = "none" THEN "wanted" ELSE w

\* The person's prompt. With a turn open it queues; with the driver up it opens a turn; else it queues and asks a start.
Submit ==
    /\ given < MaxPrompts
    /\ given' = given + 1
    /\ stopped' = FALSE
    /\ IF turn
       THEN q' = q + 1 /\ UNCHANGED <<wait, alive, down, turn, sent>>
       ELSE IF alive
       THEN turn' = TRUE /\ sent' = sent + 1 /\ UNCHANGED <<wait, alive, down, q>>
       ELSE q' = q + 1 /\ down' = FALSE /\ wait' = Asked(wait) /\ UNCHANGED <<alive, turn, sent>>
    /\ UNCHANGED <<dropped, spawns, oks>>

Take ==
    /\ wait = "wanted"
    /\ wait' = "loading"
    /\ UNCHANGED <<alive, down, stopped, turn, q, given, sent, dropped, spawns, oks>>

\* The driver starts on the definition that landed, and the queue's oldest prompt opens its first turn.
Started ==
    /\ spawns' = spawns + 1
    /\ alive' = TRUE /\ down' = FALSE
    /\ IF q > 0 /\ ~stopped
       THEN q' = q - 1 /\ turn' = TRUE /\ sent' = sent + 1
       ELSE UNCHANGED <<q, turn, sent>>

\* Fault "late-lands": an answer nobody waits on starts a driver anyway.
LandOk ==
    /\ spawns < MaxStarts
    /\ IF wait = "loading" \/ (Fault = "late-lands" /\ ~alive)
       THEN oks' = oks + (IF wait = "loading" THEN 1 ELSE 0) /\ wait' = "none" /\ Started
       ELSE UNCHANGED <<wait, alive, down, turn, q, sent, spawns, oks>>
    /\ UNCHANGED <<stopped, given, dropped>>

\* Fault "refused-starts": a definition that cannot be read starts the driver without one (v2 before this row).
LandRefused ==
    /\ spawns < MaxStarts
    /\ IF wait # "loading" THEN UNCHANGED <<wait, alive, down, turn, q, sent, spawns>>
       ELSE /\ wait' = "none"
            /\ IF Fault = "refused-starts" THEN Started
               ELSE down' = TRUE /\ UNCHANGED <<alive, turn, q, sent, spawns>>
    /\ UNCHANGED <<stopped, given, dropped, oks>>

\* The person's stop: the wait ends and the queued prompts go. An open turn ends when the harness says so.
Stop ==
    /\ wait' = "none" /\ stopped' = TRUE
    /\ dropped' = dropped + q /\ q' = 0
    /\ UNCHANGED <<alive, down, turn, given, sent, spawns, oks>>

TurnEnds ==
    /\ turn
    /\ IF q > 0 /\ ~stopped
       THEN q' = q - 1 /\ sent' = sent + 1 /\ UNCHANGED turn
       ELSE turn' = FALSE /\ UNCHANGED <<q, sent>>
    /\ UNCHANGED <<wait, alive, down, stopped, given, dropped, spawns, oks>>

DriverEnds ==
    /\ alive
    /\ alive' = FALSE /\ turn' = FALSE /\ down' = TRUE
    /\ UNCHANGED <<wait, stopped, q, given, sent, dropped, spawns, oks>>

\* An explicit start (the admin's, a restart's second half) of a driver that is not up.
Start ==
    /\ ~alive
    /\ wait' = Asked(wait)
    /\ UNCHANGED <<alive, down, stopped, turn, q, given, sent, dropped, spawns, oks>>

Next == Submit \/ Take \/ LandOk \/ LandRefused \/ Stop \/ TurnEnds \/ DriverEnds \/ Start

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ wait \in {"none", "wanted", "loading"}
    /\ {alive, down, stopped, turn} \subseteq BOOLEAN
    /\ {q, given, sent, dropped} \subseteq 0..MaxPrompts
    /\ {spawns, oks} \subseteq 0..MaxStarts

\* Every driver started on a definition read for that start, and no other.
OneReadPerStart == spawns = oks
\* A driver that is up waits for nothing.
UpWaitsForNothing == alive => wait = "none"
\* A turn needs a driver.
TurnNeedsDriver == turn => alive
\* Every prompt was sent, waits, or was dropped by the person's stop.
NoPromptLost == given = sent + q + dropped
\* An idle driver that is up and not stopped holds no prompt back.
NothingHeldBack == (alive /\ ~turn /\ ~stopped) => q = 0
=============================================================================
