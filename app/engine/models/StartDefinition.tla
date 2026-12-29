------------------------------ MODULE StartDefinition ------------------------------
\* Row 1.16: a driver's start waits for its AI's definition (app/drivers/sessions.cpp start_driver,
\* take_wanted_definitions, definition_landed, blank_slate, drain_queue_internal), one session.
\* wait: none, wanted (a start asked, not yet taken by the engine's loop), loading (its read is out). A landing is good
\* for one start. The person's prompts given meanwhile wait in the queue. CommittedLoad.tla has the read itself and that
\* a superseded read never lands; here a landing may come at any time after it was asked, wanted or not any more.
\* The read is a job of the server's (async_jobs.h server_job_owner), so an AI's stop neither ends nor refuses it.
EXTENDS Naturals

CONSTANTS MaxPrompts, MaxStarts, Fault

\* stopEnded: a read was refused or ended because its AI was stopped.
\* The instructions ride the conversation's first prompt (Grok, Muse). conv: the harness has a conversation. owed: that
\* conversation is still to be told them. carried: the open turn's prompt told them; cut before its end, they are owed
\* again. lost: the running driver was handed over by a swap, so the text its start composed is not in this process.
\* untold: a prompt that owed them went without them.
\* goOn: the queue's first is the server's own word to go on, for a turn its restart cut (restart.cpp, AppOwedWork.tla).
\* restarting: a /restart waits to see its fresh driver up; the AI is stopped till then (AppRestart.tla has the whole of it).
\* Two moments of it are one step here: the old driver still ending, with the start owed and no wait yet
\* (app/drivers/tests/restart_test.cpp), and the fresh one up and not yet seen (AppRestart.tla, pending and seen).
VARIABLES wait, alive, down, stopped, turn, q, given, sent, dropped, spawns, oks, stopEnded, conv, owed, carried, lost, untold, restarting, goOn
VARIABLES recoveryOwed, stoppedTurn

ride == <<conv, owed, carried, lost, untold>>
vars == <<wait, alive, down, stopped, turn, q, given, sent, dropped, spawns, oks, stopEnded, ride, restarting, goOn,
          recoveryOwed, stoppedTurn>>

Init ==
    /\ wait = "none" /\ alive = FALSE /\ down = FALSE /\ stopped = FALSE /\ turn = FALSE
    /\ q = 0 /\ given = 0 /\ sent = 0 /\ dropped = 0 /\ spawns = 0 /\ oks = 0
    /\ stopEnded = FALSE /\ conv = FALSE /\ owed = FALSE /\ carried = FALSE /\ lost = FALSE /\ untold = FALSE /\ restarting = FALSE /\ goOn = FALSE
    /\ recoveryOwed = FALSE /\ stoppedTurn = FALSE

Asked(w) == IF w = "none" THEN "wanted" ELSE w

\* A cut turn's prompt may not have been heard: what it carried is owed again.
Cut == owed' = (owed \/ carried) /\ carried' = FALSE /\ UNCHANGED <<conv, lost, untold>>

\* The person's prompt. With a turn open it queues; with the driver up it opens a turn; else it queues and asks a start.
\* A driver handed over before its first prompt is stopped and started again, on a definition of its own. Fault
\* "handover-forgets": it is given the prompt with what this process has.
Submit ==
    /\ given < MaxPrompts
    /\ given' = given + 1
    /\ stopped' = FALSE /\ restarting' = FALSE
    /\ IF turn
       THEN q' = q + 1 /\ UNCHANGED <<wait, alive, down, turn, sent, ride>>
       ELSE IF alive /\ (~(owed /\ lost) \/ Fault = "handover-forgets")
       THEN /\ turn' = TRUE /\ sent' = sent + 1
            /\ carried' = owed /\ owed' = FALSE /\ untold' = (untold \/ (owed /\ lost))
            /\ UNCHANGED <<wait, alive, down, q, conv, lost>>
       ELSE q' = q + 1 /\ alive' = FALSE /\ down' = FALSE /\ wait' = Asked(wait) /\ UNCHANGED <<turn, sent, ride>>
    /\ UNCHANGED <<dropped, spawns, oks, stopEnded, goOn>>

\* The read goes out. Fault "stop-ends-read": as the AI's own job, which its stop refuses.
Take ==
    /\ wait = "wanted"
    /\ IF Fault = "stop-ends-read" /\ stopped
       THEN wait' = "none" /\ down' = TRUE /\ stopEnded' = TRUE
       ELSE wait' = "loading" /\ UNCHANGED <<down, stopEnded>>
    /\ UNCHANGED <<alive, stopped, turn, q, given, sent, dropped, spawns, oks, ride, restarting, goOn>>

\* The driver starts on the definition that landed, and the queue's oldest prompt opens its first turn.
Started ==
    /\ spawns' = spawns + 1
    /\ alive' = TRUE /\ down' = FALSE
    /\ IF q > 0 /\ ~stopped
       THEN q' = q - 1 /\ turn' = TRUE /\ sent' = sent + 1
            /\ carried' = (owed \/ ~conv) /\ owed' = FALSE
       ELSE owed' = (owed \/ ~conv) /\ UNCHANGED <<q, turn, sent, carried>>
    /\ conv' = TRUE /\ lost' = FALSE /\ UNCHANGED untold
    /\ goOn' = (goOn /\ stopped)

\* Fault "late-lands": an answer nobody waits on starts a driver anyway.
LandOk ==
    /\ spawns < MaxStarts
    /\ IF wait = "loading" \/ (Fault = "late-lands" /\ ~alive)
       THEN /\ oks' = oks + (IF wait = "loading" THEN 1 ELSE 0) /\ wait' = "none" /\ Started
            \* The restart's driver is up: the stop ends, and the AI waits for the person.
            /\ stopped' = (stopped /\ ~restarting) /\ restarting' = FALSE
       ELSE UNCHANGED <<wait, alive, down, stopped, turn, q, sent, spawns, oks, ride, restarting, goOn>>
    /\ UNCHANGED <<given, dropped, stopEnded>>

\* Fault "refused-starts": a definition that cannot be read starts the driver without one (v2 before this row).
LandRefused ==
    /\ spawns < MaxStarts
    /\ IF wait # "loading" THEN UNCHANGED <<wait, alive, down, turn, q, sent, spawns, ride, restarting, goOn>>
       ELSE /\ wait' = "none" /\ restarting' = FALSE
            /\ IF Fault = "refused-starts" THEN Started
               ELSE down' = TRUE /\ UNCHANGED <<alive, turn, q, sent, spawns, ride, goOn>>
    /\ UNCHANGED <<stopped, given, dropped, oks, stopEnded>>

\* The person's stop: the wait ends and the queued prompts go. An open turn ends when the harness says so.
Stop ==
    /\ wait' = "none" /\ stopped' = TRUE
    /\ dropped' = dropped + q /\ q' = 0 /\ restarting' = FALSE /\ goOn' = FALSE
    /\ UNCHANGED <<alive, down, turn, given, sent, spawns, oks, stopEnded, ride>>

TurnEnds ==
    /\ turn
    /\ IF q > 0 /\ ~stopped
       THEN q' = q - 1 /\ sent' = sent + 1 /\ UNCHANGED turn
       ELSE turn' = FALSE /\ UNCHANGED <<q, sent>>
    /\ carried' = FALSE
    /\ goOn' = (goOn /\ stopped)
    /\ UNCHANGED <<wait, alive, down, stopped, given, dropped, spawns, oks, stopEnded, conv, owed, lost, untold, restarting>>

\* The walk ends a running driver via handle_driver_crash. That exit is not a failed start.
\* AppOwedWork counts consecutive start failures and checks the hold at kMaxFailedStarts.
DriverEnds ==
    LET asks == q > 0 /\ ~stopped IN
    /\ alive
    /\ alive' = FALSE /\ turn' = FALSE /\ down' = ~asks
    /\ wait' = IF asks THEN "wanted" ELSE wait
    /\ Cut
    /\ UNCHANGED <<stopped, q, given, sent, dropped, spawns, oks, stopEnded, restarting, goOn>>

\* An explicit start (the admin's) of a driver that is not up.
Start ==
    /\ ~alive
    /\ wait' = Asked(wait)
    /\ UNCHANGED <<alive, down, stopped, turn, q, given, sent, dropped, spawns, oks, stopEnded, ride, restarting, goOn>>

\* The person's /restart: the stop, the old driver's end with its open turn, and a start, in one step.
Restart ==
    /\ stopped' = TRUE /\ dropped' = dropped + q /\ q' = 0 /\ goOn' = FALSE
    /\ alive' = FALSE /\ turn' = FALSE /\ down' = FALSE /\ wait' = "wanted" /\ restarting' = TRUE
    /\ Cut
    /\ UNCHANGED <<given, sent, spawns, oks, stopEnded>>

\* A swap hands the running driver to the next process. What its start composed stays behind.
Handover ==
    /\ alive /\ ~turn
    /\ lost' = TRUE
    /\ UNCHANGED <<wait, alive, down, stopped, turn, q, given, sent, dropped, spawns, oks, stopEnded, conv, owed, carried, untold, restarting, goOn>>

\* /clear: a new conversation, which has been told nothing yet. The driver ends; the next prompt starts one.
Clear ==
    /\ alive' = FALSE /\ turn' = FALSE /\ down' = FALSE /\ wait' = "none" /\ restarting' = FALSE 
    /\ conv' = FALSE /\ owed' = FALSE /\ carried' = FALSE
    /\ dropped' = dropped + q /\ q' = 0 /\ goOn' = FALSE
    /\ UNCHANGED <<stopped, given, sent, spawns, oks, stopEnded, lost, untold>>

\* The server ends and starts again, and polls the session once. The wait is not stored and the queue is: what is
\* queued asks its start again, one that was refused before included. A turn the server's end cut is told to go on, ahead of
\* what waits, unless that word waits already. A driver that ran is gone, as in DriverEnds. Fault "reopen-forgets": nothing
\* asks.
Reopen ==
    LET cut == ((turn /\ ~stoppedTurn) \/ recoveryOwed) /\ ~stopped /\ ~goOn
        waits == q + (IF cut THEN 1 ELSE 0)
        asks == waits > 0 /\ ~stopped /\ Fault # "reopen-forgets"
    IN
    /\ given + 1 <= MaxPrompts \/ ~cut
    /\ alive' = FALSE /\ turn' = FALSE /\ restarting' = FALSE
    /\ q' = waits /\ given' = given + (waits - q) /\ goOn' = (goOn \/ cut)
    /\ down' = FALSE
    /\ wait' = IF asks THEN "wanted" ELSE "none"
    /\ Cut
    /\ UNCHANGED <<stopped, sent, dropped, spawns, oks, stopEnded>>

\* A failed open turn owes a continuation if no intervening turn opens before cold recovery. A person can
\* queue another prompt after stopping the old turn without turning its interrupted work back into a debt.
RecoveryAfter(op) ==
    /\ recoveryOwed' = CASE op \in {"stop", "restart", "clear", "reopen"} \/ sent' > sent -> FALSE
                         [] op = "ends" -> recoveryOwed \/ (turn /\ ~stoppedTurn)
                         [] OTHER -> recoveryOwed
    /\ stoppedTurn' = (turn' /\ (op = "stop" \/ (stoppedTurn /\ sent' = sent)))

Ops == {"submit", "take", "ok", "refused", "stop", "turn", "ends", "start", "restart", "reopen", "handover", "clear"}
Step(op) ==
    /\ CASE op = "submit"   -> Submit
         [] op = "take"     -> Take
         [] op = "ok"       -> LandOk
         [] op = "refused"  -> LandRefused
         [] op = "stop"     -> Stop
         [] op = "turn"     -> TurnEnds
         [] op = "ends"     -> DriverEnds
         [] op = "start"    -> Start
         [] op = "restart"  -> Restart
         [] op = "reopen"   -> Reopen
         [] op = "handover" -> Handover
         [] op = "clear"    -> Clear
         [] OTHER           -> FALSE
    /\ RecoveryAfter(op)

Next == \E op \in Ops : Step(op)

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ wait \in {"none", "wanted", "loading"}
    /\ {alive, down, stopped, turn, stopEnded, conv, owed, carried, lost, untold, restarting, goOn,
        recoveryOwed, stoppedTurn} \subseteq BOOLEAN
    /\ {q, given, sent, dropped} \subseteq 0..MaxPrompts
    /\ {spawns, oks} \subseteq 0..MaxStarts

\* Every driver started on a definition read for that start, and no other.
OneReadPerStart == spawns = oks
\* A driver that is up waits for nothing.
UpWaitsForNothing == alive => wait = "none"
\* A restart that is starting has a start under way, and the AI is stopped meanwhile.
RestartIsStarting == restarting => stopped /\ ~alive /\ wait # "none"
\* The word to go on waits once, and only in the queue.
GoOnWaits == goOn => q > 0
\* A turn needs a driver.
TurnNeedsDriver == turn => alive
\* Every prompt was sent, waits, or was dropped by the person's stop.
NoPromptLost == given = sent + q + dropped
\* An idle driver that is up and not stopped holds no prompt back.
NothingHeldBack == (alive /\ ~turn /\ ~stopped) => q = 0
\* A prompt that may go and has no driver has a start under way.
\* No prompt that owes the conversation its AI's definition goes without it.
ToldFirst == ~untold
NoneStranded == (q > 0 /\ ~alive /\ ~down /\ ~stopped) => wait # "none"
\* A stop of the AI never ends the read of a start asked after it (/restart).
StopEndsNoRead == ~stopEnded
=============================================================================
