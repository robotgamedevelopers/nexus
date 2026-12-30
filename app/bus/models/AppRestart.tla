----------------------------- MODULE AppRestart -----------------------------
(* The person's /stop and /restart of one AI on the v2 server, as the code     *)
(* holds it: the driver session manager (app/drivers), the bus (app/bus), the  *)
(* session cursor (app/sync) and the engine that joins them (app/engine).      *)
(* Beside AppStopHold (the stop alone, one AI, one inbox), which is unchanged. *)
(*                                                                              *)
(* The owner's rules (Glenn; app/common/stop_rule.h carries his words). Each    *)
(* invariant below names the rule it states.                                    *)
(*   R1  /restart is the full /stop path and then a fresh driver. It is never   *)
(*       refused and never asks. It ends in exactly one of two ways: a fresh    *)
(*       driver that is ready, or a named failure with the AI stopped.          *)
(*   R2  The blank slate: /stop and /restart clear everything of that AI: the   *)
(*       open turn, the queue (the person's queued prompts included), steers.   *)
(*   R3  Mail from other AIs to a stopped AI is held, and is given once, only   *)
(*       after the person's own next prompt. After /restart the fresh driver    *)
(*       waits; the person goes first; held mail then runs once.                *)
(*   R4  Stopped stays stopped: nothing but the person starts a stopped AI.     *)
(*       What its harness would do by itself, a timer or a loop it keeps, ends  *)
(*       with its driver: /stop ends each driver at its first idle point, and   *)
(*       the person's next prompt goes on in the conversation on a fresh one.   *)
(*                                                                              *)
(* Two AIs, three tabs (sessions): AI a has a1 and a2, AI b has b1. CodexAIs    *)
(* names the AIs whose harness boots (Codex: initialize, then thread open); a   *)
(* driver of any other harness needs no boot. The person and the outside world  *)
(* act on the tabs of the AIs in Actors; mail comes from the other AI. Each     *)
(* message is an id in Ids, per tab, taken again once nothing of it is left.    *)
(*                                                                              *)
(* One step is one operation of the person's or one outside event, followed by  *)
(* the engine's ticks until nothing changes (Settle): that is what the walk     *)
(* (app/tests/restart_walk.cpp) applies and records, so AppRestartTrace can     *)
(* require each recorded step to be the action here that its operation names.   *)
(* Every action is a function of the state before it: the code decides, the     *)
(* outside world only chooses which event comes next.                           *)
(* The standalone configurations explore bounded stop and restart states with  *)
(* timed recovery disabled. The integration trace enables timed recovery.      *)
(* AppOwedWork checks the recovery clock and retry budget separately.           *)
(*                                                                              *)
(* The code keeps every rule (AppRestartTrace.cfg, Defects = {}). Defects are   *)
(* the ways it once departed from them, kept as reversed cases: with Defects =  *)
(* {} the model is the rules and every invariant holds. Each name makes the     *)
(* model do what the code does at the lines given beside it, so that (1) TLC    *)
(* shows which invariant that defect breaks and (2) a trace of the code can be  *)
(* checked past a defect already known. Lines are of v2 at a172a85b1, before     *)
(* the code was fixed.                                                          *)
(*   "NoSeenGate"     restart.cpp restart_driver, restart_end_and_start: the     *)
(*                    fresh driver is started and the answer says so at once     *)
(*                    ("started"), for every harness; nothing waits to see it    *)
(*                    alive, and the AI stays stopped until the person prompts.  *)
(*   "WaitsForTurn"   restart.cpp restart_driver (:84-90), restart_step; poll_   *)
(*                    session (sessions.cpp:2540), drain_queue_internal (:1502): *)
(*                    a tab with a turn open keeps its old driver until that     *)
(*                    turn ends, the driver exits or 10 s pass, and only then   *)
(*                    is it ended and a fresh one started; a /stop meanwhile    *)
(*                    does not take that start back. (Only with NoSeenGate.)     *)
(*   "QueuedIsBusy"   engine.cpp EngineBusWakeSink::deliver (:116-128): a       *)
(*                    message the driver accepted into its queue (turn 0: a     *)
(*                    Codex driver still booting, a queue already waiting) is   *)
(*                    answered BusyRetryLater, so the bus keeps it and gives it  *)
(*                    again at every dispatch: the queue takes a copy each time. *)
(*   "CursorUntouched" engine.cpp dispatch_window_prompts, apply_slash_command: *)
(*                    the session cursor's stop is neither set by /stop or       *)
(*                    /restart nor ended by the person's prompt.                 *)
(*   "SiblingKeepsHold" engine.cpp dispatch_window_prompts (:2916-2936): after  *)
(*                    the person's prompt was accepted, a failure to write what *)
(*                    another tab of the AI held leaves the bus stopped.         *)
(*   "EnterKeepsRestart" sessions.cpp end_stop_by_person, as it first met a     *)
(*                    pending restart: the person's empty Enter ended the stop  *)
(*                    and not the restart, whose fresh driver, once seen, put    *)
(*                    the AI back to waiting for the person.                     *)
(*   "KillWithheld"   engine.cpp apply_slash_command (:2472-2478), sessions.cpp *)
(*                    blank_slate: a /stop whose stop line cannot be written    *)
(*                    leaves the turn running on its driver. (With NoSeenGate a *)
(*                    /restart ignores the failed line and waits, as above.)     *)
(* The first code of pull request #2144 (Make /restart the stop path, then a    *)
(* fresh driver) departed in these ways: "KillWithheld" also for /restart (a session whose stop    *)
(* line fails is neither ended nor started and the restart fails); "Latch-      *)
(* Overrides" (only the fresh driver's own exit ends restart_pending, and at     *)
(* Ready it sets await_person whatever the person did since); "ReadyAtFork" (a  *)
(* driver that does not boot is ready the instant it is spawned);                *)
(* "PendingHidesExit" (the exit of a fresh driver seen alive is not taken in      *)
(* while the restart is pending).                                                *)
(*                                                                              *)
(* Fault is a reversed witness: one wrong thing, in the model. "EarlyMail": a   *)
(* restart that becomes ready ends the hold as a prompt does. "DeadReady": the  *)
(* fresh driver is dead and the restart is called ready. "OldLive": the old     *)
(* driver outlives the restart. The walk has the same three faults in code      *)
(* (--faulty-KIND), which AppRestartTrace must reject.                          *)
(*                                                                              *)
(* Needs names the AIs whose driver starts wait for what they need             *)
(* (app/drivers/start_gate.cpp): first the AI's definition, then its account's  *)
(* login, then the launch. A start that waits has no driver. What it waits for  *)
(* comes ("arrive") or is refused ("refuse"), at any time later, or after the   *)
(* person has stopped the AI, when it starts nothing. A refusal ends the start: *)
(* a restart it belongs to fails, and the person's prompt stays in the queue.   *)
(* Its reversed witnesses (Fault): "StopKeepsWait": a /stop leaves the wait, so *)
(* an answer after it starts a stopped AI. "SiblingWaits": a restart that fails *)
(* leaves the other tab waiting. "PromptDropped": a refused start drops the     *)
(* person's prompt it was for. "NoLogin": launched on the definition alone.     *)
(* "RefusalRetries": a queue poll asks for a definition after a refusal.        *)
(* "StopKeepsDriver": a /stop leaves an idle driver running, as v2 did: what     *)
(* its harness has set for later goes off in a stopped AI.                       *)
(* Not here: the old driver of a restart or a stop that is still ending while the start    *)
(* is owed (Runtime::start_owed; a step here ends it at once), and a start        *)
(* refused at once, with no wait. Both are app/drivers/tests/restart_test.cpp's.  *)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS CodexAIs, Needs, Actors, QMax, MailMax, Defects, Fault

ASSUME "WaitsForTurn" \in Defects => "NoSeenGate" \in Defects

AIs == {"a", "b"}
Tabs == {"a1", "a2", "b1"}
Ids == 1..MailMax
AiOf == [t \in Tabs |-> IF t = "b1" THEN "b" ELSE "a"]
TabsOf(a) == {t \in Tabs : AiOf[t] = a}
Codex(t) == AiOf[t] \in CodexAIs
Waits(t) == AiOf[t] \in Needs
\* A driver started for the tab may not take a prompt at once: it boots, or its start may wait (starts_before_prompt).
Pre(t) == Codex(t) \/ Waits(t)
Is(d) == d \in Defects
TrackTimedRecovery == FALSE
\* The configurations of liveness alone set this: see Told.
ForLiveness == FALSE
Yes == TRUE

VARIABLES
    tab,       \* per tab, what the driver session manager and the bus hold of it (TabState below)
    busStop,   \* per AI: BusState.stopped (bus.cpp stop_by_person)
    busAwait,  \* per AI: the bus's hold for the person after a ready restart (#2144; never set on v2)
    curStop,   \* per AI: the session cursor's stop (session_cursor.h blank_slate, prompted_by_person)
    out,       \* what the last step did, as the host of the drivers saw it (StepOut below)
    last,      \* the last step: [op, tab]
    ghost      \* what the rules need remembered that the code does not hold (Ghost below)

vars == <<tab, busStop, busAwait, curStop, out, last, ghost>>

(* One tab. Beside each field, where the code holds it.                        *)
(*   proc     "live" or "none": the driver process the manager holds, as the   *)
(*            host knows it (Runtime::proc and the process itself).            *)
(*   need     "none", or what a start waits for with no driver: "def", the AI's *)
(*            definition (Runtime::definition Wanted, Loading), "login", its   *)
(*            account's (Runtime::login_wait).                                 *)
(*   boot     "ready", "init", "thread": Runtime::codex_boot.                   *)
(*   turn     "none", "person", "peer": SessionSnapshot::open_turn and         *)
(*            open_turn_is_peer.                                               *)
(*   intr     "no", "sent", "unsent": the open turn is one the person stopped  *)
(*            (Runtime::discard_steers_for_turn), and whether its stop line    *)
(*            reached the driver.                                              *)
(*   q        SessionSnapshot::queue: {} is a prompt of the person's, a set of *)
(*            ids a prompt carrying those messages of other AIs.               *)
(*   stopped  SessionSnapshot::stopped_by_person.                              *)
(*   awaitP   the tab waits for the person after a ready restart (#2144).      *)
(*   pending  a restart waits to see its fresh driver alive; seen: it was      *)
(*            (#2144's Runtime::restart_pending, seen_restart_alive).          *)
(*   wait     v2's Runtime::restart_pending: the restart waits for the stopped *)
(*            turn to end before it ends the old driver (WaitsForTurn).        *)
(*   down     SessionSnapshot::driver_down.                                    *)
(*   wr       "ok", "closed", "full": whether a line can be written to the     *)
(*            driver (the outside world's: its stdin closed, its queue full).  *)
(*   ends     the person stopped the AI: the driver ends once it is idle        *)
(*            (Runtime::end_after_stop).                                         *)
(*   closing  the driver has exited and the session is not yet reset           *)
(*            (Runtime::closing_since_ms).                                      *)
(*   stale    drivers of the tab still running that were started before its    *)
(*            AI's latest /restart (the host's count).                         *)
(*   said     the driver has written a line that was read (the host's word).   *)
(*   bh, bq   the bus's messages for the tab: held (MessageStage::Held), and   *)
(*            waiting for a driver to take them (Queued, WakeFailed).          *)
(*   w        messages written to a driver of the tab at least once that are  *)
(*            still held, waiting or queued somewhere (the host's word).       *)
(*   fs, sh   SessionSnapshot::failed_starts and starts_held: drivers in a row *)
(*            that ended before they finished a turn, and whether nexus stopped *)
(*            starting it after three (app/drivers/peer_start.h).               *)
(*   fin      Runtime::finished_since_start: this driver finished a turn.       *)
(*   tr       messages the bus has offered the driver at least once            *)
(*            (BusMessage::turn): only a new one tries a held start again.     *)
TabState == [proc : {"live", "none"}, need : {"none", "def", "login"}, boot : {"ready", "init", "thread"},
             turn : {"none", "person", "peer"}, intr : {"no", "sent", "unsent"},
             q : Seq(SUBSET Ids), stopped : BOOLEAN, awaitP : BOOLEAN,
             pending : BOOLEAN, seen : BOOLEAN, wait : BOOLEAN, down : BOOLEAN,
             wr : {"ok", "closed", "full"}, ends : BOOLEAN, closing : BOOLEAN, stale : 0..1, said : BOOLEAN,
             bh : SUBSET Ids, bq : SUBSET Ids, w : SUBSET Ids,
             fs : 0..3, sh : BOOLEAN, fin : BOOLEAN, tr : SUBSET Ids, refused : BOOLEAN, retryHeld : BOOLEAN,
             error : BOOLEAN, holdFed : BOOLEAN,
             rec : [kind : {"none", "quiet", "work"}, left : 0..120000, runs : 0..3, window : 0..600000]]

Answers == {"none", "ready", "starting", "failed", "waiting", "started"}

(* What one step did. spawned: drivers started, per tab. gave: messages of     *)
(* other AIs written to a driver of the tab for the first time. again: written *)
(* a second time or more. took: the person's prompt of this step was accepted. *)
(* wrote: it was written to the tab's driver. pre: of gave, written to the     *)
(* prompt's tab before the prompt was. answer: what a /restart told the person:*)
(* "ready", "starting" (not yet seen alive), "failed"; on v2 "waiting" (for    *)
(* open turns to stop) or "started" (it ends now and starts again).            *)
(* freshRetries records which tabs actually retried through a fresh dispatch. *)
StepOut == [spawned : [Tabs -> Nat], gave : [Tabs -> Nat], again : [Tabs -> Nat],
            pre : Nat, took : BOOLEAN, wrote : BOOLEAN, answer : Answers, freshRetries : SUBSET Tabs]

\* (Functions over the tabs and the AIs are written out as records here, never as [t \in Tabs |-> ...] inside an
\* operator: TLC 1.7.4 keeps such a constructor lazy and evaluates it later in the wrong context.)
Zero == [a1 |-> 0, a2 |-> 0, b1 |-> 0]
NoOut == [spawned |-> Zero, gave |-> Zero, again |-> Zero, pre |-> 0, took |-> FALSE, wrote |-> FALSE,
          answer |-> "none", freshRetries |-> {}]

UnionQ(q) == UNION {q[i] : i \in DOMAIN q}
PeersOf(q) == SelectSeq(q, LAMBDA e : e # {})
PersonsIn(q) == Len(SelectSeq(q, LAMBDA e : e = {}))
\* Every message of other AIs for the tab still held, waiting or queued.
Live(x) == x.bh \cup x.bq \cup UnionQ(x.q)
\* Of those, the ones no driver has been given yet.
Outstanding(x) == Cardinality(Live(x) \ x.w)
\* The id a new message for the tab takes: the least one not in use.
NewId(x) == CHOOSE i \in Ids \ Live(x) : \A j \in Ids \ Live(x) : i <= j

\* The whole state as one record, so that an action is a function of it.
Cur == [s |-> tab, busStop |-> busStop, busAwait |-> busAwait, curStop |-> curStop, o |-> out]

\* F over the tabs of an AI, and over every tab, in the order the manager's map and the engine's poll take them.
OverTabs(F(_, _), C, a) == IF a = "a" THEN F(F(C, "a1"), "a2") ELSE F(C, "b1")
OverAll(F(_, _), C) == F(F(F(C, "a1"), "a2"), "b1")
\* Every tab of the AI replaced by F of it.
EachTab(F(_), C, a) ==
    IF a = "a" THEN [C EXCEPT !.s["a1"] = F(C.s["a1"]), !.s["a2"] = F(C.s["a2"])]
    ELSE [C EXCEPT !.s["b1"] = F(C.s["b1"])]

\* Messages S written to the tab's driver: the host counts each first write and each one after.
Write(C, t, S) ==
    [C EXCEPT !.o.gave[t] = @ + Cardinality(S \ C.s[t].w), !.o.again[t] = @ + Cardinality(S \cap C.s[t].w),
              !.s[t].w = @ \cup S]

-----------------------------------------------------------------------------
(* The driver session manager (app/drivers/sessions.cpp, restart.cpp).        *)

\* start_driver: a fresh process; a Codex one starts its boot.
Spawn(C, t) ==
    [C EXCEPT !.s[t].proc = "live", !.s[t].boot = IF Codex(t) THEN "init" ELSE "ready",
              !.s[t].wr = "ok", !.s[t].said = FALSE, !.s[t].down = FALSE, !.s[t].fin = FALSE,
              !.o.spawned[t] = @ + 1]

\* start_driver with no driver running (pass_start_gate): a start with needs waits for the first; asked again while it
\* waits, it goes on waiting.
Start(C, t) == IF ~Waits(t) THEN Spawn(C, t) ELSE IF C.s[t].need # "none" THEN C
               ELSE [C EXCEPT !.s[t].need = "def"]

\* The process ends and the session is reset (the handle's end, then reset_dead_driver).
Kill(C, t) ==
    [C EXCEPT !.s[t].proc = "none", !.s[t].boot = "ready", !.s[t].turn = "none", !.s[t].intr = "no",
              !.s[t].wr = "ok", !.s[t].said = FALSE, !.s[t].ends = FALSE, !.s[t].closing = FALSE,
              !.s[t].stale = IF Fault = "OldLive" THEN @ ELSE 0]

\* end_stopped_driver: the driver of an AI the person stopped ends at its first idle point.
EndStopped(C, t) ==
    LET x == C.s[t] IN
    IF x.ends /\ x.proc = "live" /\ x.turn = "none" /\ x.boot = "ready" /\ ~x.closing
      THEN Kill(C, t) ELSE C

\* open_turn_internal with a prompt of the person's (S = {}) or one carrying the messages S. "open": written to
\* the driver. "queued": a Codex driver still boots, or the start waits, so the prompt waits in the queue. "fail": the write failed and
\* nothing changed. "refused": the driver is down, or closing.
OpenTurn(C, t, S) ==
    IF C.s[t].down \/ C.s[t].closing THEN [c |-> C, r |-> "refused"]
    ELSE LET C1 == IF C.s[t].proc = "live" THEN C ELSE Start(C, t) IN
         IF C1.s[t].boot # "ready" \/ C1.s[t].need # "none"
           THEN [c |-> [C1 EXCEPT !.s[t].q = Append(@, S)], r |-> "queued"]
         ELSE IF C1.s[t].wr # "ok" THEN [c |-> C1, r |-> "fail"]
         ELSE [c |-> Write([C1 EXCEPT !.s[t].turn = IF S = {} THEN "person" ELSE "peer", !.s[t].error = FALSE,
                                     !.s[t].rec.kind = "none", !.s[t].rec.left = 0], t, S),
               r |-> "open"]

\* drain_queue_internal: the queue's oldest prompt opens a turn, unless the session is stopped, down, in a turn,
\* waits on a restart (v2's restart_pending), or waits for the person with another AI's prompt at the front.
Drain(C0, t) ==
    LET C == EndStopped(C0, t)
        x == C.s[t]
        down == x.down /\ ~(Fault = "RefusalRetries" /\ x.refused)
    IN
    IF x.closing \/ x.wait \/ x.q = <<>> \/ x.turn # "none" \/ down \/ x.sh \/ x.stopped THEN [c |-> C, ok |-> TRUE]
    ELSE IF x.awaitP /\ Head(x.q) # {} THEN [c |-> C, ok |-> TRUE]
    ELSE LET C1 == IF Pre(t) /\ x.proc # "live" THEN [Start(C, t) EXCEPT !.s[t].refused = FALSE]
                   ELSE IF Codex(t) /\ x.boot # "ready" THEN [C EXCEPT !.s[t].refused = FALSE]
                   ELSE C IN
         IF C1.s[t].boot # "ready" \/ C1.s[t].need # "none" THEN [c |-> C1, ok |-> TRUE]
         ELSE LET S == Head(x.q)
                  R == OpenTurn([C1 EXCEPT !.s[t].q = Tail(@)], t, S)
              IN IF R.r = "open" THEN [c |-> R.c, ok |-> TRUE]
                 ELSE [c |-> [R.c EXCEPT !.s[t].q = <<S>> \o @], ok |-> FALSE]

\* Any prompt, the person's or another AI's, tries a held start again from a count of 0 (submit_prompt).
Retry(C, t) == [C EXCEPT !.s[t].refused = FALSE, !.s[t].sh = FALSE,
                         !.s[t].fs = IF C.s[t].sh THEN 0 ELSE @]

\* submit_prompt, the person's: it ends the stop and goes first, ahead of everything that waited. wrote: the
\* prompt was written to the driver (else it waits in the queue, or was not accepted).
SubmitPerson(C00, t) ==
    LET C == Retry(EndStopped(C00, t), t)
        x == C.s[t]
        first == x.stopped \/ x.awaitP
        Clear(D) == [D EXCEPT !.s[t].stopped = FALSE, !.s[t].awaitP = FALSE]
    IN
    IF x.turn # "none" \/ x.closing THEN
        LET Q == [C EXCEPT !.s[t].refused = C00.s[t].refused] IN
        IF first THEN [c |-> [Clear(Q) EXCEPT !.s[t].q = <<{}>> \o @], ok |-> TRUE, wrote |-> FALSE]
        ELSE [c |-> [Q EXCEPT !.s[t].q = Append(@, {})], ok |-> TRUE, wrote |-> FALSE]
    ELSE
        LET C1 == [C EXCEPT !.s[t].down = FALSE] IN
        IF x.q # <<>> /\ (~first \/ Pre(t)) THEN
            LET C2 == IF first THEN [Clear(C1) EXCEPT !.s[t].q = <<{}>> \o @]
                      ELSE [C1 EXCEPT !.s[t].q = Append(@, {})]
                D == Drain(C2, t)
            IN [c |-> IF ~D.ok /\ x.down THEN [D.c EXCEPT !.s[t].down = TRUE] ELSE D.c, ok |-> TRUE,
                \* Written now only if it went to the front and the drain opened its turn.
                wrote |-> first /\ D.c.s[t].turn = "person" /\ Len(D.c.s[t].q) = Len(C2.s[t].q) - 1]
        ELSE
            LET R == OpenTurn(IF first THEN Clear(C1) ELSE C1, t, {}) IN
            IF R.r \in {"open", "queued"} THEN [c |-> R.c, ok |-> TRUE, wrote |-> R.r = "open"]
            \* None of it was written: it is taken all the same, waits at the front and goes at a later event, or with the
            \* next driver (keep_refused_prompt).
            ELSE IF R.r = "fail" THEN [c |-> [Clear(R.c) EXCEPT !.s[t].q = <<{}>> \o @], ok |-> TRUE, wrote |-> FALSE]
            ELSE [c |-> [R.c EXCEPT !.s[t].stopped = x.stopped, !.s[t].awaitP = x.awaitP,
                                    !.s[t].down = x.down],
                  ok |-> FALSE, wrote |-> FALSE]

\* end_stop_by_person: the person prompted the AI in another tab; what this tab held goes now.
EndStop(C, t) ==
    IF ~C.s[t].stopped /\ ~C.s[t].awaitP THEN [c |-> C, ok |-> TRUE]
    ELSE Drain([C EXCEPT !.s[t].stopped = FALSE, !.s[t].awaitP = FALSE,
                         !.s[t].refused = IF C.s[t].q # <<>> THEN FALSE ELSE @], t)

EndStopC(C, t) == EndStop(C, t).c

\* Whether the stop line of the tab's open turn can not be written.
StopWriteFails(C, t) == C.s[t].turn # "none" /\ C.s[t].proc = "live" /\ C.s[t].wr # "ok"

\* blank_slate: stopped first; the person's queued prompts dropped, other AIs' kept; the open turn stopped at the
\* harness by its stop line (none is written to a driver that has exited). A start that waits is over (end_start_wait).
BlankSlate(C, t) ==
    LET x == C.s[t]
        sent == x.proc = "live" /\ x.wr = "ok"
    IN [C EXCEPT !.s[t].stopped = TRUE, !.s[t].awaitP = FALSE, !.s[t].q = PeersOf(@),
                 !.s[t].rec.kind = IF @ = "work" THEN "quiet" ELSE @,
                 !.s[t].need = IF Fault = "StopKeepsWait" THEN @ ELSE "none",
                 !.s[t].intr = IF x.turn = "none" THEN @ ELSE IF sent \/ @ = "sent" THEN "sent" ELSE "unsent"]

\* restart_end_and_start (v2): the old driver ended, a fresh one started, then the queue tried (which a stop holds).
EndStart(C, t) ==
    LET old == C.s[t].proc = "live"
        K == [Kill(C, t) EXCEPT !.s[t].wait = FALSE, !.s[t].down = FALSE, !.s[t].fs = 0, !.s[t].sh = FALSE,
                                !.s[t].stale = IF Fault = "OldLive" /\ old THEN 1 ELSE 0]
        F == IF Fault = "DeadReady" THEN [K EXCEPT !.o.spawned[t] = @ + 1] ELSE Spawn(K, t)
    IN Drain(F, t).c

\* (seen says something only of a pending tab; the code leaves it set after a restart is ready, and so does this.)
UnPend(x) == IF x.pending THEN [x EXCEPT !.pending = FALSE, !.seen = FALSE] ELSE x
ClearPending(C, a) == EachTab(UnPend, C, a)

\* fail_pending_restart_group (#2144): the restart failed; every tab of the AI stays stopped.
FailedTab(x) == [x EXCEPT !.pending = FALSE, !.seen = FALSE, !.stopped = TRUE, !.awaitP = FALSE,
                          !.error = TRUE,
                          !.need = IF Fault = "SiblingWaits" THEN @ ELSE "none"]
FailGroup(C, a) == EachTab(FailedTab, C, a)

\* release_held_for_person (#2144): the stop ends, and the tab waits for the person.
ReadyTab(x) == [x EXCEPT !.pending = FALSE, !.seen = TRUE, !.stopped = FALSE, !.awaitP = TRUE]
\* For every pending tab of the AI. (Fault EarlyMail: and the hold ends there and then, as a prompt would end it.)
ReleasedTab(x) == IF x.pending THEN ReadyTab(x) ELSE x
Release(C, a) ==
    LET R == EachTab(ReleasedTab, C, a) IN
    IF Fault = "EarlyMail"
      THEN [OverTabs(EndStopC, R, a) EXCEPT !.busStop[a] = FALSE, !.busAwait[a] = FALSE,
                                            !.curStop[a] = IF Is("CursorUntouched") THEN @ ELSE FALSE]
      ELSE R

\* A restart whose fresh drivers are not yet seen alive: every tab stopped and pending.
StartingTab(x) == [x EXCEPT !.pending = TRUE, !.seen = FALSE, !.stopped = TRUE, !.awaitP = FALSE]

\* The fresh driver seen alive: once every pending tab of the AI has been, they are released.
Seen(C, t) ==
    IF ~C.s[t].pending THEN C
    ELSE LET C1 == [C EXCEPT !.s[t].seen = TRUE]
             a == AiOf[t]
         IN IF \E u \in TabsOf(a) : C1.s[u].pending /\ ~C1.s[u].seen THEN C1 ELSE Release(C1, a)

\* A driver that ended before it finished a turn is a failed start; after three in a row nothing starts it
\* (count_failed_start).
FailedStarts(x) == IF x.fin THEN x.fs ELSE IF x.fs < 3 THEN x.fs + 1 ELSE 3

\* AppOwedWork checks the recovery clock and retry budget. The integration trace takes that clock at the
\* beginning of each operation and checks what the due work does through the start gate and bus.
OweRecovery(C, t, kind) ==
    LET r == C.s[t].rec IN
    IF ~TrackTimedRecovery \/ r.runs = 3 THEN C
    ELSE [C EXCEPT !.s[t].rec.kind = IF @ = "work" THEN @ ELSE kind,
                    !.s[t].rec.left = IF r.kind # "none" THEN @ ELSE <<5000, 30000, 120000>>[r.runs + 1]]

\* A failure can leave already accepted work. It starts on the next poll, independently of a timed continuation.
DrainOwed(C, t) ==
    LET x == C.s[t] IN
    IF x.q = <<>> \/ x.stopped \/ x.awaitP \/ x.sh \/ x.refused \/ C.busStop[AiOf[t]] THEN C
    ELSE Drain([C EXCEPT !.s[t].down = FALSE], t).c

RecoverDue(C, t) ==
    LET x == C.s[t]
        r == x.rec
    IN IF ~TrackTimedRecovery \/ r.kind = "none" \/ r.left # 0 \/ x.stopped \/ x.awaitP \/ x.pending \/ x.wait \/ x.refused \/ x.sh \/
          x.need # "none" \/ x.turn # "none" \/ x.boot # "ready" \/ x.closing \/ C.busStop[AiOf[t]]
       THEN C
       ELSE LET D == IF r.kind = "work" THEN Kill(C, t) ELSE C
                R == [D EXCEPT !.s[t].down = FALSE, !.s[t].error = FALSE, !.s[t].rec.kind = "none", !.s[t].rec.left = 0,
                               !.s[t].rec.runs = @ + 1, !.s[t].rec.window = IF r.runs = 0 THEN 600000 ELSE @,
                               !.s[t].q = IF r.kind = "work" THEN <<{}>> \o @ ELSE @]
            IN DrainOwed(R, t)

\* fail_codex_boot (an error reply, a timeout, a boot write that fails, an exit before the thread is ready), and
\* by the rule the same for any fresh driver not seen alive in time. By the rule a restart that waits on this
\* driver has failed (LatchOverrides: #2144 returns before observe_pending_restart, so the flag stays).
BootFail(C, t) ==
    LET K == [Kill(C, t) EXCEPT !.s[t].down = TRUE, !.s[t].error = TRUE, !.s[t].fs = FailedStarts(C.s[t]),
                                !.s[t].sh = @ \/ FailedStarts(C.s[t]) = 3]
        R == OweRecovery(K, t, "quiet") IN
    IF C.s[t].pending /\ ~Is("LatchOverrides") THEN FailGroup(R, AiOf[t])
    ELSE IF TrackTimedRecovery /\ R.s[t].rec.kind = "none" THEN DrainOwed(R, t) ELSE R

-----------------------------------------------------------------------------
(* The bus and the cursor (app/bus/bus.cpp, app/sync/session_cursor.h), and   *)
(* the engine's wake sink (app/engine/engine.cpp EngineBusWakeSink::deliver). *)

HoldTab(x) == [x EXCEPT !.bh = x.bh \cup x.bq, !.bq = {}]

\* cursor blank_slate and bus stop_by_person: stopped, and every message for the AI held.
BusStopAi(C, a) ==
    EachTab(HoldTab, [C EXCEPT !.busStop[a] = TRUE, !.busAwait[a] = FALSE,
                               !.curStop[a] = IF Is("CursorUntouched") THEN @ ELSE TRUE], a)

\* bus hold_for_person and cursor prompted_by_person (#2144): not stopped, and mail held until the person prompts.
HoldForPerson(C, a) ==
    EachTab(HoldTab, [C EXCEPT !.busStop[a] = FALSE, !.busAwait[a] = TRUE,
                               !.curStop[a] = IF Is("CursorUntouched") THEN @ ELSE FALSE], a)

\* bus and cursor prompted_by_person: the hold ends (dispatch then releases what was held).
BusPrompted(C, a) ==
    [C EXCEPT !.busStop[a] = FALSE, !.busAwait[a] = FALSE,
              !.curStop[a] = IF Is("CursorUntouched") THEN @ ELSE FALSE]

\* dispatch_session and the wake sink, for one tab: held while the AI is stopped or awaits the person; else every
\* waiting message goes to the tab's driver as one prompt: a steer of the open turn, or a turn of its own, behind
\* what its queue holds. A prompt the driver only queued is taken (the bus is done with it), unless
\* QueuedIsBusy: then the bus keeps it and gives it again at its next dispatch. k is how many dispatches of the
\* tab this is in a row with nothing else between (a tick has two: the bus's own tick, then dispatch_all); they
\* do what one does, but that under QueuedIsBusy the driver's queue takes a copy at each.
BusDispatch(C, t, k) ==
    LET a == AiOf[t]
        x == C.s[t]
        S == x.bh \cup x.bq
        \* The prompt is in the driver's queue: the bus is done with it; or (QueuedIsBusy) it keeps it, and the
        \* tick's other dispatch, which still sees the tab as the tick's poll left it (bus.cpp on_driver_poll: no
        \* turn open), puts another copy in the queue unless the first opened a turn.
        Keep(D) == IF ~Is("QueuedIsBusy") THEN [D EXCEPT !.s[t].bq = {}]
                   ELSE IF k = 1 \/ D.s[t].turn # "none" THEN D ELSE [D EXCEPT !.s[t].q = Append(@, S)]
    IN
    IF C.busStop[a] \/ C.busAwait[a] THEN [C EXCEPT !.s[t] = HoldTab(x)]
    ELSE IF x.retryHeld \/ x.need # "none" \/ (~Is("QueuedIsBusy") /\ (x.closing \/ x.boot # "ready"))
         THEN [C EXCEPT !.s[t].bh = {}, !.s[t].bq = S]
    ELSE LET C1 == [C EXCEPT !.s[t].bh = {}, !.s[t].bq = S, !.s[t].tr = @ \cup S]
         IN IF S = {} THEN C1
            ELSE IF x.stopped \/ x.awaitP \/ (x.turn = "none" /\ x.q # <<>> /\ Head(x.q) = {}) THEN C1
            \* A driver that is not running is started for it (peer start), unless nexus stopped starting it and none
            \* of S is new.
            ELSE IF (x.proc # "live" /\ ~x.closing) \/ x.down THEN
                 IF (x.sh \/ (x.refused /\ x.proc = "none" /\ ~x.closing)) /\ S \subseteq x.tr
                 THEN [C1 EXCEPT !.s[t].retryHeld = TrackTimedRecovery]
                 \* One that boots is started, and the message stays the bus's until it takes a prompt.
                 ELSE IF Pre(t) /\ ~Is("QueuedIsBusy") THEN
                     LET D == Start([Retry(C1, t) EXCEPT !.s[t].down = FALSE], t)
                     IN IF x.refused /\ ~(S \subseteq x.tr) THEN [D EXCEPT !.o.freshRetries = @ \cup {t}] ELSE D
                 ELSE LET C2 == [Retry(C1, t) EXCEPT !.s[t].down = FALSE] IN
                      IF x.q # <<>> THEN
                          LET D == Drain([C2 EXCEPT !.s[t].q = Append(@, S)], t)
                          IN Keep(IF D.ok THEN D.c ELSE [D.c EXCEPT !.s[t].down = x.down])
                      ELSE LET R == OpenTurn(C2, t, S) IN
                           IF R.r = "open" THEN [R.c EXCEPT !.s[t].bq = {}]
                           ELSE IF R.r = "queued" THEN Keep(R.c)
                           ELSE [R.c EXCEPT !.s[t].down = x.down]
            ELSE IF x.turn # "none" THEN
                 IF x.intr # "no" \/ x.wr # "ok" \/ x.closing THEN C1
                 ELSE [Write(C1, t, S) EXCEPT !.s[t].bq = {}]
            \* A driver starting or ending takes no prompt: the message stays the bus's (driver_not_ready), where a stop
            \* finds it and its receipt is true. (QueuedIsBusy: v2 put it in the driver's queue all the same.)
            ELSE IF ~Is("QueuedIsBusy") /\ (x.closing \/ x.boot # "ready") THEN C1
            ELSE IF x.closing THEN Keep([C1 EXCEPT !.s[t].q = Append(@, S)])
            ELSE IF x.q # <<>> THEN Keep(Drain([C1 EXCEPT !.s[t].q = Append(@, S)], t).c)
            ELSE LET R == OpenTurn(C1, t, S) IN
                 IF R.r = "open" THEN [R.c EXCEPT !.s[t].bq = {}]
                 ELSE IF R.r = "queued" THEN Keep(R.c)
                 ELSE R.c

-----------------------------------------------------------------------------
(* The engine's tick (engine.cpp tick_bus): each tab's driver is polled, then *)
(* the bus dispatches twice (its own tick, then dispatch_all: BusDispatch     *)
(* with k = 2); again until nothing changes, or 16 ticks, as the walk's       *)
(* settle does.                                                               *)

\* The session of a driver that has exited is reset; a turn it had open leaves it down; what waits in its queue is
\* tried on a fresh driver (poll_session's closing branch).
ExitReset(C, t) ==
    LET x == C.s[t]
        n == FailedStarts(x)
        K == [Kill(C, t) EXCEPT !.s[t].down = x.down \/ x.turn # "none", !.s[t].error = x.error \/ x.turn # "none",
                                !.s[t].fs = n,
                                !.s[t].sh = @ \/ n = 3]
        R == IF K.s[t].down \/ K.s[t].error
             THEN OweRecovery(K, t, IF x.turn # "none" /\ x.intr = "no" THEN "work" ELSE "quiet") ELSE K
    IN DrainOwed(R, t)

\* poll_session with nothing to read: a Codex restart's fresh driver whose boot is done is seen alive (#2144); a
\* restart that waited for its stopped turn ends the old driver once the turn is over (v2 restart_step); a waiting
\* queue is tried again. A session a #2144 restart still waits on is left alone.
RecoveryPoll(C, t) ==
    LET x0 == C.s[t]
        B == IF x0.need = "none" /\ x0.rec.kind = "none" /\ x0.rec.window = 0 /\ ~x0.down /\ ~x0.error
             THEN [C EXCEPT !.s[t].rec.runs = 0] ELSE C
    IN RecoverDue(B, t)

PollTab(C, t) ==
    LET R == RecoveryPoll(C, t)
        C1 == IF Codex(t) /\ R.s[t].pending /\ R.s[t].proc = "live" /\ R.s[t].boot = "ready"
                THEN Seen(R, t) ELSE R
        x == C1.s[t]
    IN IF x.pending THEN C1
       ELSE IF x.wait THEN (IF x.turn = "none" THEN EndStart(C1, t) ELSE C1)
       ELSE IF x.need # "none" THEN C1
       ELSE IF x.closing THEN ExitReset(C1, t)
       \* What waits in the queue with no driver and none asked for is tried on a fresh one.
       ELSE IF Pre(t) /\ x.proc = "none" /\ x.q # <<>> THEN Drain(C1, t).c
       ELSE IF x.proc = "live" /\ x.turn = "none" /\ x.q # <<>> THEN Drain(C1, t).c
       ELSE C1

\* tick_bus (#2144): a tab that waits for the person while the bus still says stopped moves the bus to the hold.
TickHold(C, t) ==
    IF C.s[t].awaitP /\ ~C.s[t].stopped /\ C.busStop[AiOf[t]] THEN HoldForPerson(C, AiOf[t]) ELSE C

Dispatch2(C, t) == BusDispatch(C, t, 2)
Holds(x) == x.sh \/ (x.refused /\ x.proc = "none" /\ ~x.closing)
FeedHolds(C) ==
    LET changed == \E a \in AIs : Cardinality({u \in TabsOf(a) : Holds(C.s[u])}) #
                                  Cardinality({u \in TabsOf(a) : C.s[u].holdFed})
        Feed(D, t) == [D EXCEPT !.s[t].holdFed = Holds(C.s[t]), !.s[t].retryHeld = IF changed THEN FALSE ELSE @]
    IN IF TrackTimedRecovery THEN OverAll(Feed, C) ELSE C
AfterPoll(C) == OverAll(Dispatch2, FeedHolds(OverAll(TickHold, C)))
Round(C) == AfterPoll(OverAll(PollTab, C))

RECURSIVE SettleN(_, _)
SettleN(C, k) == LET N == Round(C) IN IF N = C \/ k <= 1 THEN N ELSE SettleN(N, k - 1)
Settle(C) == SettleN(C, 16)

-----------------------------------------------------------------------------
(* The person's operations (engine.cpp dispatch_window_prompts,               *)
(* apply_slash_command).                                                      *)

Other(t) == IF t = "a1" THEN "a2" ELSE "a1"

\* The person's prompt in the tab. It ends the stop in every tab of the AI and on the bus, and goes first.
DoPrompt(C, t) ==
    LET a == AiOf[t]
        S == SubmitPerson(C, t)
    IN IF ~S.ok THEN S.c
       ELSE LET C1 == [S.c EXCEPT !.o.took = TRUE, !.o.wrote = S.wrote]
                \* The rule: the person's prompt is the end of a restart that was still starting.
                C2 == IF Is("LatchOverrides") THEN C1 ELSE ClearPending(C1, a)
            IN IF ~(C.busStop[a] \/ C.busAwait[a]) THEN C2
               ELSE LET E == IF a = "a" THEN EndStop(C2, Other(t)) ELSE [c |-> C2, ok |-> TRUE]
                    \* The rule: the person has prompted, so the hold ends (SiblingKeepsHold: the code leaves the
                    \* bus stopped when what the other tab held could not be written to its driver).
                    IN IF E.ok \/ ~Is("SiblingKeepsHold") THEN BusPrompted(E.c, a) ELSE E.c

\* The person's empty Enter in a tab they stopped or restarted, with nothing of theirs queued (engine
\* session_actions.cpp): it sends nothing, and ends the stop, and a restart still starting, as a prompt does.
DoEnter(C, t) ==
    LET a == AiOf[t]
        C1 == IF Is("EnterKeepsRestart") THEN C ELSE ClearPending(C, a)
        C2 == EndStopC([C1 EXCEPT !.o.took = TRUE], t)
    IN BusPrompted(IF a = "a" THEN EndStopC(C2, Other(t)) ELSE C2, a)

\* /stop in the tab: the blank slate of its AI. By the rule an open turn whose stop line cannot be written is ended
\* with its driver (KillWithheld: the code leaves it running), and a restart still starting is taken back.
\* Its driver ends now, or once the stopped turn or the boot is over.
DoStop(C, t) ==
    LET a == AiOf[t]
        Ends(D, u) == IF Fault = "StopKeepsDriver" THEN D
                      ELSE EndStopped([D EXCEPT !.s[u].ends = D.s[u].proc = "live"], u)
        One(D, u) == IF StopWriteFails(D, u) /\ ~Is("KillWithheld") THEN Kill(BlankSlate(D, u), u)
                     ELSE Ends(BlankSlate(D, u), u)
        C1 == OverTabs(One, BusStopAi(C, a), a)
    IN IF Is("LatchOverrides") THEN C1 ELSE ClearPending(C1, a)

\* /restart on v2 (NoSeenGate): every tab's blank slate, then its old driver ended and a fresh one started now,
\* or (WaitsForTurn) once its open turn is over; the answer says it started, or waits. The AI stays stopped.
\* restart.cpp restart_driver, restart_end_and_start.
RestartV2(C, t) ==
    LET a == AiOf[t]
        One(D, u) ==
            LET B == BlankSlate(D, u) IN
            IF Is("WaitsForTurn") /\ B.s[u].turn # "none" /\ B.s[u].proc = "live"
              THEN [B EXCEPT !.s[u].wait = TRUE, !.s[u].stale = 1]
              ELSE EndStart(B, u)
        C1 == OverTabs(One, BusStopAi(C, a), a)
    IN [C1 EXCEPT !.o.answer = IF \E u \in TabsOf(a) : C1.s[u].wait THEN "waiting" ELSE "started"]

\* /restart by the rule (and #2144): the blank slate of its AI, then every tab's driver ended and a fresh one
\* started; ready once every fresh driver is seen alive.
RestartRule(C, t) ==
    LET a == AiOf[t]
        \* KillWithheld: a tab whose stop line cannot be written is neither ended nor started, and the restart fails.
        kept == IF Is("KillWithheld") THEN {u \in TabsOf(a) : StopWriteFails(C, u)} ELSE {}
        \* Fault DeadReady: the fresh driver is dead.
        Fresh(D, u) == IF Fault = "DeadReady" THEN [D EXCEPT !.o.spawned[u] = @ + 1] ELSE Start(D, u)
        One(D, u) ==
            LET B == BlankSlate(D, u) IN
            IF u \in kept THEN [B EXCEPT !.s[u].stale = IF B.s[u].proc = "live" THEN 1 ELSE @]
            ELSE LET old == B.s[u].proc = "live"
                     K == [Kill(B, u) EXCEPT !.s[u].pending = FALSE, !.s[u].seen = FALSE, !.s[u].down = FALSE,
                                             !.s[u].fs = 0, !.s[u].sh = FALSE,
                                             !.s[u].stale = IF Fault = "OldLive" /\ old THEN 1 ELSE @]
                 IN Fresh(K, u)
        C1 == OverTabs(One, BusStopAi(C, a), a)
        \* A fresh Codex driver boots. One of any other harness is, by the rule, starting until its first line is
        \* read (ReadyAtFork: #2144 calls it ready at once). (Fault DeadReady: and ready all the same.)
        starting == Fault # "DeadReady" /\ \E u \in TabsOf(a) : Pre(u) \/ ~Is("ReadyAtFork")
    IN
    IF kept # {} THEN [FailGroup(C1, a) EXCEPT !.o.answer = "failed"]
    ELSE IF starting THEN [EachTab(StartingTab, C1, a) EXCEPT !.o.answer = "starting"]
    ELSE LET C2 == [EachTab(ReadyTab, C1, a) EXCEPT !.o.answer = "ready"]
             C3 == HoldForPerson(C2, a)
         IN IF Fault = "EarlyMail" THEN BusPrompted(OverTabs(EndStopC, C3, a), a) ELSE C3

DoRestart(C, t) == IF Is("NoSeenGate") THEN RestartV2(C, t) ELSE RestartRule(C, t)

\* Another AI's message for the tab (bus.cpp send): held if its AI is stopped or awaits the person, or behind an
\* older held one; else waiting. The send dispatches the tab at once (auto_dispatch), and the rpc then pumps one
\* tick of the engine (engine.cpp handle_rpc bus.send, pump_sync); then the ticks follow.
DoMail(C, t) ==
    LET a == AiOf[t]
        i == NewId(C.s[t])
        C1 == IF C.busStop[a] \/ C.busAwait[a] \/ C.s[t].bh # {}
                THEN [C EXCEPT !.s[t].bh = @ \cup {i}]
                ELSE [C EXCEPT !.s[t].bq = @ \cup {i}]
    IN Round(BusDispatch([C1 EXCEPT !.s[t].retryHeld = FALSE], t, 1))

-----------------------------------------------------------------------------
(* The outside world: the driver, and time.                                   *)

\* A line of output from the tab's driver (sessions.cpp poll_session).
DoOut(C, t) == Seen([C EXCEPT !.s[t].said = TRUE], t)

\* The driver ends the open turn (Done): the queue's oldest prompt opens the next (apply_driver_message).
DoDone(C, t) == Drain([C EXCEPT !.s[t].turn = "none", !.s[t].intr = "no", !.s[t].said = TRUE,
                                          !.s[t].fin = TRUE, !.s[t].fs = 0], t).c

\* A Codex boot step answered: initialize, then the thread. The step after initialize is written to the driver;
\* if that write fails the boot has failed.
DoBootOk(C, t) ==
    LET x == C.s[t] IN
    IF x.boot = "init" THEN
        IF x.wr # "ok" THEN BootFail(C, t) ELSE [C EXCEPT !.s[t].boot = "thread", !.s[t].said = TRUE]
    ELSE LET ready == Seen([C EXCEPT !.s[t].boot = "ready", !.s[t].said = TRUE], t) IN
         \* Recovery was checked while booting. Finish this poll's drain and bus dispatch before polling again.
         AfterPoll(IF x.pending THEN ready ELSE Drain(ready, t).c)

DoBootErr(C, t) == BootFail(C, t)

\* The driver process exits on its own (poll_session's closing branch). A restart that waits on this driver: on v2
\* (WaitsForTurn) the old driver's exit lets the restart go on; by the rule (#2144) a fresh driver's exit fails
\* the restart. PendingHidesExit: #2144 says so only of a driver not yet seen alive.
DoExit(C, t) ==
    LET x == C.s[t] IN
    IF x.wait THEN EndStart(C, t)
    ELSE IF x.pending THEN
        IF Is("PendingHidesExit") /\ x.seen /\ x.boot = "ready"
          THEN [C EXCEPT !.s[t].proc = "none", !.s[t].closing = TRUE, !.s[t].wr = "ok", !.s[t].said = FALSE,
                         !.s[t].stale = 0]
          ELSE FailGroup(Kill(C, t), AiOf[t])
    ELSE IF x.boot # "ready" THEN BootFail(C, t)
    ELSE ExitReset(C, t)

\* The time budgets pass (kCodexBootStepTimeoutMs, 45 s): every boot still
\* running has failed, and by the rule so has every fresh driver of a restart that has not been seen alive; a
\* restart that waits for its stopped turn ends the old driver now.
Unseen(C, t) == C.s[t].proc = "live" /\ (C.s[t].boot # "ready" \/ (C.s[t].pending /\ ~C.s[t].seen))
\* A non-booting restart driver that never speaks counts as failed, but the group stays stopped. There is no
\* quiet boot recovery to consume after this failure (restart.cpp observe_pending_restart).
SilentRestart(C, t) ==
    LET n == FailedStarts(C.s[t])
        D == [Kill(C, t) EXCEPT !.s[t].down = TRUE, !.s[t].fs = n, !.s[t].sh = @ \/ n = 3]
    IN FailGroup(D, AiOf[t])
\* (Which tabs is asked of the state before: the one polled first fails the restart, and every other silent one ends too.)
DoTimeout(C) ==
    LET Tab(D, t) ==
            LET R == RecoveryPoll(D, t) IN
            IF R.s[t].wait THEN EndStart(R, t)
            ELSE IF Unseen(C, t) THEN IF ~Codex(t) /\ C.s[t].boot = "ready" THEN SilentRestart(R, t) ELSE BootFail(R, t)
            ELSE IF R.s[t].proc = "live" /\ R.s[t].turn # "none" /\ R.s[t].intr = "sent"
                 THEN DrainOwed(Kill(R, t), t) ELSE R
    \* The timed-out drivers were polled in this tick. The bus may start one before its next recovery poll.
    IN AfterPoll(OverAll(Tab, C))

\* What the tab's start waits for is there (definition_landed, login_answered; start_arrived): it goes on to its next
\* need, and after the last one the driver starts and the queue is tried.
DoArrive(C, t) ==
    IF C.s[t].need = "def" /\ Fault # "NoLogin" THEN [C EXCEPT !.s[t].need = "login"]
    ELSE Drain(Spawn([C EXCEPT !.s[t].need = "none"], t), t).c

\* It is refused (refuse_start): down, and the restart it belongs to has failed. A refusal outside a restart
\* holds the accepted queue, still shown to the person, without counting a failed start or retrying by itself.
DoRefuse(C, t) ==
    LET n == FailedStarts([C.s[t] EXCEPT !.fin = FALSE])
        D == [C EXCEPT !.s[t].need = "none", !.s[t].down = TRUE, !.s[t].error = TRUE,
                       !.s[t].q = IF Fault = "PromptDropped" THEN PeersOf(@) ELSE @]
    IN IF C.s[t].pending THEN FailGroup(D, AiOf[t])
       ELSE IF Fault = "RefusalCounts" THEN [D EXCEPT !.s[t].refused = TRUE, !.s[t].fin = FALSE,
                                                      !.s[t].fs = n, !.s[t].sh = @ \/ n = 3]
       ELSE [D EXCEPT !.s[t].refused = TRUE]

DoWr(C, t, w) == [C EXCEPT !.s[t].wr = w]

-----------------------------------------------------------------------------
(* One step: the operation, then the engine's ticks.                          *)

Ops == {"prompt", "enter", "stop", "restart", "mail", "out", "done", "exit", "bootok", "booterr", "timeout",
        "stdinclose", "queuefull", "queuedrain", "arrive", "refuse"}

\* What the outside world can do in a state. The walk offers an operation only when this holds.
Can(C, op, t) ==
    LET x == C.s[t]
        up == x.proc = "live"
    IN CASE op = "prompt"     -> Len(x.q) < QMax
         [] op = "enter"      -> (x.stopped \/ x.awaitP) /\ PersonsIn(x.q) = 0
         [] op = "stop"       -> TRUE
         [] op = "restart"    -> TRUE
         [] op = "mail"       -> Len(x.q) < QMax /\ Cardinality(Live(x)) < MailMax
         [] op = "out"        -> up /\ x.boot = "ready"
         [] op = "done"       -> up /\ x.boot = "ready" /\ x.turn # "none"
         [] op = "exit"       -> up
         [] op = "bootok"     -> up /\ x.boot # "ready"
         [] op = "booterr"    -> up /\ x.boot # "ready"
         [] op = "timeout"    -> \E u \in Tabs : \/ Unseen(C, u) \/ C.s[u].stale > 0
                                                 \/ (C.s[u].proc = "live" /\ ~C.s[u].said)
         [] op = "stdinclose" -> up /\ x.wr # "closed"
         [] op = "queuefull"  -> up /\ x.wr = "ok"
         [] op = "queuedrain" -> up /\ x.wr = "full"
         [] op = "arrive"     -> x.need # "none"
         [] op = "refuse"     -> x.need # "none"

Do(C, op, t) ==
    CASE op = "prompt"     -> DoPrompt(C, t)
      [] op = "enter"      -> DoEnter(C, t)
      [] op = "stop"       -> DoStop(C, t)
      [] op = "restart"    -> DoRestart(C, t)
      [] op = "mail"       -> DoMail(C, t)
      [] op = "out"        -> DoOut(C, t)
      [] op = "done"       -> DoDone(C, t)
      [] op = "exit"       -> DoExit(C, t)
      [] op = "bootok"     -> DoBootOk(C, t)
      [] op = "booterr"    -> DoBootErr(C, t)
      [] op = "timeout"    -> DoTimeout(C)
      [] op = "stdinclose" -> DoWr(C, t, "closed")
      [] op = "queuefull"  -> DoWr(C, t, "full")
      [] op = "queuedrain" -> DoWr(C, t, "ok")
      [] op = "arrive"     -> DoArrive(C, t)
      [] op = "refuse"     -> DoRefuse(C, t)

\* A message written and no longer held, waiting or queued anywhere is gone, and its id free again.
Forget(x) == [x EXCEPT !.w = x.w \cap Live(x), !.tr = @ \cap Live(x)]

\* Two states that differ only in what nothing reads any more are one. A field is put to its resting value here once no
\* action, no invariant and no other field can tell what it was, so every behaviour and every verdict stays (with timed
\* recovery, in the trace, all are kept as the code has them):
\*   error  is read by RecoveryPoll, to put rec.runs to 0, and by ExitReset, to call OweRecovery. Without timed recovery
\*          runs is always 0 and OweRecovery changes nothing.
\*   seen   is read of a pending tab alone (Seen, DoExit, Unseen), and StartingTab, which makes a tab pending, clears it.
\*   fin    is read by FailedStarts, of a driver that is live or has just ended (closing); Spawn, the one way to a live
\*          driver, clears it.
Rest(x) == IF TrackTimedRecovery THEN x
           ELSE [x EXCEPT !.error = FALSE, !.seen = @ /\ x.pending, !.fin = @ /\ (x.proc = "live" \/ x.closing)]

\* pre: what the step gave the prompt's tab before the person's prompt was written to it. A prompt written at all
\* is written by submit_prompt, before anything else of the step; one that waits, or was not accepted, is behind
\* everything the step gave. A /restart is followed by two settles (the walk reads its answer between them).
After(C, op, t) ==
    LET N1 == Settle(Do([C EXCEPT !.o = NoOut], op, t))
        N2 == IF op = "restart" THEN Settle(N1) ELSE N1
        N == [N2 EXCEPT !.s["a1"] = Rest(Forget(N2.s["a1"])), !.s["a2"] = Rest(Forget(N2.s["a2"])),
                        !.s["b1"] = Rest(Forget(N2.s["b1"]))]
    IN IF op = "prompt" /\ ~N.o.wrote THEN [N EXCEPT !.o.pre = N.o.gave[t]] ELSE N

-----------------------------------------------------------------------------
(* What the rules need remembered. It is computed from the operation and the  *)
(* states before and after it alone, never set by an action.                  *)
(*   owed      per AI: the person stopped or restarted it and has not         *)
(*             prompted it since (R3: mail waits exactly that long).          *)
(*   stopOwed  per AI: the person's stop is in force (R4): from /stop, or     *)
(*             from /restart until its fresh drivers are ready.               *)
(*   rs        per AI: "none", or where its last /restart is: "starting",     *)
(*             "ready", "failed" (R1); on v2 "waiting" for the stopped turns, *)
(*             then "started".                                                *)
(*   fresh     per AI: its restart became ready in the step just taken.       *)
(*   early, lost, woke, touched: a step broke R3 (mail before the person),    *)
(*             lost a message, started a stopped AI (R4), or changed another  *)
(*             AI than the one stopped or restarted (R2: of that AI).         *)
(*   ungated   a driver was started before what its start needs was there.     *)
(*   dropped   the answer to a start that waited lost a prompt of the person's. *)
Ghost == [owed : [AIs -> BOOLEAN], stopOwed : [AIs -> BOOLEAN],
          rs : [AIs -> Answers], fresh : [AIs -> BOOLEAN],
          early : BOOLEAN, lost : BOOLEAN, woke : BOOLEAN, touched : BOOLEAN, dropped : BOOLEAN, ungated : BOOLEAN,
          refusalChanged : BOOLEAN]

Ghost0 == [owed |-> [a |-> FALSE, b |-> FALSE], stopOwed |-> [a |-> FALSE, b |-> FALSE],
           rs |-> [a |-> "none", b |-> "none"], fresh |-> [a |-> FALSE, b |-> FALSE],
           early |-> FALSE, lost |-> FALSE, woke |-> FALSE, touched |-> FALSE, dropped |-> FALSE, ungated |-> FALSE,
           refusalChanged |-> FALSE]

GaveAi(N, a) == IF a = "a" THEN N.o.gave["a1"] + N.o.gave["a2"] ELSE N.o.gave["b1"]
OutstandingAi(C, a) == IF a = "a" THEN Outstanding(C.s["a1"]) + Outstanding(C.s["a2"]) ELSE Outstanding(C.s["b1"])
IsReady(N, a) == \A u \in TabsOf(a) : ~N.s[u].stopped /\ N.s[u].awaitP /\ ~N.s[u].pending
AnyPending(N, a) == \E u \in TabsOf(a) : N.s[u].pending
AnyWait(N, a) == \E u \in TabsOf(a) : N.s[u].wait

\* g after the step (op, t) that took the state C to N.
GhostNext(g, op, t, C, N) ==
    LET me == AiOf[t]
        person == op \in {"prompt", "enter", "stop", "restart"}
        Rs(a) ==
            IF person /\ a = me THEN
                IF op = "restart" THEN N.o.answer
                ELSE IF op = "stop" THEN "none"
                ELSE IF N.o.took THEN "none" ELSE g.rs[a]
            ELSE IF g.rs[a] = "starting" /\ ~AnyPending(N, a)
                   THEN IF IsReady(N, a) THEN "ready" ELSE "failed"
            ELSE IF g.rs[a] = "waiting" /\ ~AnyWait(N, a) THEN "started"
            ELSE g.rs[a]
        Owed(a) ==
            IF person /\ a = me THEN (IF op \in {"prompt", "enter"} THEN g.owed[a] /\ ~N.o.took ELSE TRUE)
            ELSE g.owed[a]
        StopOwed(a) ==
            IF person /\ a = me THEN
                IF op = "stop" THEN TRUE
                ELSE IF op = "restart" THEN N.o.answer # "ready"
                ELSE g.stopOwed[a] /\ ~N.o.took
            ELSE g.stopOwed[a] /\ ~(g.rs[a] = "starting" /\ Rs(a) = "ready")
        Early(a) ==
            /\ g.owed[a]
            /\ IF op = "prompt" /\ a = me THEN N.o.pre > 0 \/ (~N.o.took /\ GaveAi(N, a) > 0)
               ELSE IF op = "enter" /\ a = me THEN ~N.o.took /\ GaveAi(N, a) > 0
               ELSE GaveAi(N, a) > 0
        Lost(a) ==
            OutstandingAi(C, a) + (IF op = "mail" /\ a = me THEN 1 ELSE 0) # OutstandingAi(N, a) + GaveAi(N, a)
        \* (A restart the person asked for that still waits for its stopped turn may start its driver later: that
        \* start is the person's. A /stop or a prompt since ends that. So is one that waited for its definition and login.)
        Theirs(a, u) == op = "arrive" /\ u = t /\ g.rs[a] = "starting" /\ C.s[u].pending
        Woke(a) ==
            /\ g.stopOwed[a]
            /\ ~(person /\ a = me)
            /\ g.rs[a] # "waiting"
            /\ \E u \in TabsOf(a) : (N.o.spawned[u] > 0 /\ ~Theirs(a, u)) \/ (C.s[u].turn = "none" /\ N.s[u].turn # "none")
        Touched(a) ==
            /\ op \in {"stop", "restart"} /\ a # me
            /\ \/ \E u \in TabsOf(a) : N.s[u] # C.s[u] \/ N.o.spawned[u] > 0 \/ N.o.gave[u] > 0
               \/ N.busStop[a] # C.busStop[a] \/ N.busAwait[a] # C.busAwait[a] \/ N.curStop[a] # C.curStop[a]
        \* One prompt of the person's may have gone to the driver that started.
        Dropped ==
            /\ op \in {"arrive", "refuse"}
            /\ \E u \in Tabs : PersonsIn(N.s[u].q) + (IF N.s[u].turn = "person" /\ C.s[u].turn # "person" THEN 1 ELSE 0)
                               < PersonsIn(C.s[u].q)
        RefusalChanged ==
            /\ op = "refuse" /\ ~C.s[t].pending
            /\ LET D == DoRefuse(C, t) IN
               \/ D.s[t].q # C.s[t].q
               \/ D.s[t].fs # C.s[t].fs \/ D.s[t].sh # C.s[t].sh
               \* The refused tab needs a definition. Even an eligible fresh dispatch can only request it.
               \/ N.o.spawned[t] # 0
               \/ /\ t \notin N.o.freshRetries
                  /\ \/ N.s[t].q # C.s[t].q
                     \/ N.s[t].fs # C.s[t].fs \/ N.s[t].sh # C.s[t].sh
                     \/ N.s[t].need # "none" \/ ~N.s[t].refused \/ ~N.s[t].down
        Fresh(a) == Rs(a) = "ready" /\ (g.rs[a] = "starting" \/ (op = "restart" /\ a = me))
    IN [owed |-> [a |-> Owed("a"), b |-> Owed("b")], stopOwed |-> [a |-> StopOwed("a"), b |-> StopOwed("b")],
        rs |-> [a |-> Rs("a"), b |-> Rs("b")], fresh |-> [a |-> Fresh("a"), b |-> Fresh("b")],
        early |-> g.early \/ \E a \in AIs : Early(a),
        lost |-> g.lost \/ \E a \in AIs : Lost(a),
        woke |-> g.woke \/ \E a \in AIs : Woke(a),
        touched |-> g.touched \/ \E a \in AIs : Touched(a),
        dropped |-> g.dropped \/ Dropped,
        refusalChanged |-> g.refusalChanged \/ RefusalChanged,
        ungated |-> g.ungated \/ \E u \in Tabs : /\ Waits(u) /\ N.o.spawned[u] > 0
                                               /\ ~(op = "arrive" /\ u = t /\ C.s[u].need = "login")]

-----------------------------------------------------------------------------
\* Every tab starts with a driver just started (a Codex one booting) or a start that waits, nothing open, nothing held.
Tab0(t) == [proc |-> IF Waits(t) THEN "none" ELSE "live", need |-> IF Waits(t) THEN "def" ELSE "none",
            boot |-> IF Codex(t) /\ ~Waits(t) THEN "init" ELSE "ready", turn |-> "none",
            intr |-> "no", q |-> <<>>, stopped |-> FALSE, awaitP |-> FALSE, pending |-> FALSE,
            seen |-> FALSE, wait |-> FALSE, down |-> FALSE, wr |-> "ok", ends |-> FALSE, closing |-> FALSE, stale |-> 0,
            said |-> FALSE, bh |-> {}, bq |-> {}, w |-> {}, fs |-> 0, sh |-> FALSE, fin |-> FALSE, tr |-> {},
            refused |-> FALSE, retryHeld |-> FALSE, error |-> FALSE, holdFed |-> FALSE,
            rec |-> [kind |-> "none", left |-> 0, runs |-> 0, window |-> 0]]

Init ==
    /\ tab = [a1 |-> Tab0("a1"), a2 |-> Tab0("a2"), b1 |-> Tab0("b1")]
    /\ busStop = [a |-> FALSE, b |-> FALSE]
    /\ busAwait = [a |-> FALSE, b |-> FALSE]
    /\ curStop = [a |-> FALSE, b |-> FALSE]
    /\ out = NoOut
    /\ last = [op |-> "init", tab |-> "a1"]
    /\ ghost = Ghost0

\* What a step leaves of itself: what it did (out), which it was (last) and what the rules remember (ghost). No action reads
\* out, last or ghost.fresh. The configurations that check a restart's end alone (ForLiveness) keep of it only what
\* RestartEnds and its fairness read: ghost.rs, and whether the step was one that fairness names.
Told(o) == IF ForLiveness THEN NoOut ELSE o
Marked(op, t) == IF ~ForLiveness THEN [op |-> op, tab |-> t]
                 ELSE IF op \in {"arrive", "refuse"} THEN [op |-> "arrive", tab |-> t]
                 ELSE IF op \in {"timeout", "restart"} THEN [op |-> op, tab |-> "a1"] ELSE [op |-> "init", tab |-> "a1"]
Remembered(g) == IF ForLiveness THEN [Ghost0 EXCEPT !.rs = g.rs] ELSE g

\* The step (op, t).
\* (\E N \in {...} makes TLC compute the step's state once, where a LET in an action is computed at each use.)
Step(op, t) ==
    /\ Can(Cur, op, t)
    /\ \E N \in {After(Cur, op, t)} :
        /\ tab' = N.s
        /\ busStop' = N.busStop
        /\ busAwait' = N.busAwait
        /\ curStop' = N.curStop
        /\ out' = Told(N.o)
        /\ last' = Marked(op, t)
        /\ ghost' = Remembered(GhostNext(ghost, op, t, Cur, N))

Next ==
    \/ \E op \in Ops \ {"timeout"}, t \in Tabs : AiOf[t] \in Actors /\ Step(op, t)
    \/ Step("timeout", "a1")

Spec == Init /\ [][Next]_vars
\* The time budgets do pass: weak fairness of the timeout step. It is written out with the step's own enabling
\* condition and its mark in last (a timeout step always changes the state), because TLC 1.7.4 evaluates
\* ENABLED Step(...) without remembering Settle's intermediate states and does not finish.
TimeoutCan == Can(Cur, "timeout", "a1")
\* And what a start waits for is answered: the read has its deadline, a login's holder must answer (start_gate.cpp).
Answered(t) == []<>(tab[t].need = "none") \/ []<>(last.op \in {"arrive", "refuse"} /\ last.tab = t)
FairSpec == Spec /\ ([]<>(~TimeoutCan) \/ []<>(last.op = "timeout")) /\ Answered("a1") /\ Answered("a2") /\ Answered("b1")
\* With starts that wait, a person who types /restart for ever puts the first need off for ever (each one takes the
\* place of the one before); the restart that ends is the last one.
FairSpecWaits == FairSpec /\ <>[](last.op # "restart")

-----------------------------------------------------------------------------
(* The invariants, each over a state record, the ghost and the last step.    *)

TypeOKOf(C, g, l) ==
    /\ C.s \in [Tabs -> TabState]
    /\ \A t \in Tabs : Len(C.s[t].q) <= QMax + MailMax
    /\ C.busStop \in [AIs -> BOOLEAN] /\ C.busAwait \in [AIs -> BOOLEAN] /\ C.curStop \in [AIs -> BOOLEAN]
    /\ C.o \in StepOut
    /\ g \in Ghost
    /\ l.op \in Ops \cup {"init"} /\ l.tab \in Tabs

\* R1. What a /restart tells the person is one of three things, never a refusal, and it is true: "ready" with
\* every tab of the AI on a live driver that has booted and been seen alive, the stop ended and mail held for the
\* person; "starting" with every tab still stopped and waiting on a live fresh driver; "failed" with every tab
\* stopped and nothing pending.
RestartAnswerTrueOf(C, g, l) ==
    l.op = "restart" =>
        LET a == AiOf[l.tab] IN
        /\ C.o.answer \in {"ready", "starting", "failed"}
        /\ C.o.answer = "ready" => /\ IsReady(C, a)
                                   /\ \A u \in TabsOf(a) : C.s[u].proc = "live" /\ C.s[u].boot = "ready" /\ C.s[u].said
                                   /\ C.busAwait[a] /\ ~C.busStop[a]
        /\ C.o.answer = "starting" => \A u \in TabsOf(a) : C.s[u].stopped /\ ~C.s[u].awaitP /\ C.s[u].pending
        /\ C.o.answer = "failed" => /\ \A u \in TabsOf(a) : C.s[u].stopped /\ ~C.s[u].awaitP /\ ~C.s[u].pending
                                    /\ C.busStop[a]

\* R1. A restart ends in exactly one of two ways. While it is starting, some tab is pending; a pending tab waits on
\* a live fresh driver, or on what its start needs first, and is still stopped. So "starting" can only end ready or failed, and (RestartEnds) it does.
RestartPendingIsRealOf(C, g, l) ==
    /\ \A a \in AIs : g.rs[a] = "starting" => AnyPending(C, a)
    /\ \A t \in Tabs : C.s[t].pending => (C.s[t].proc = "live" \/ C.s[t].need # "none") /\ C.s[t].stopped /\ ~C.s[t].awaitP

\* R1. Ready means a fresh driver that is ready: in the state where a restart has become ready, every tab of the AI
\* is on a live driver that has booted and has been seen alive (a line of its output was read).
ReadyIsSeenAliveOf(C, g, l) ==
    \A a \in AIs : g.fresh[a] => \A u \in TabsOf(a) : C.s[u].proc = "live" /\ C.s[u].boot = "ready" /\ C.s[u].said

\* R1. The fresh driver is the only one: no driver started before the AI's latest /restart still runs.
NoOldDriverOf(C, g, l) == \A t \in Tabs : C.s[t].stale = 0

\* R2. The blank slate, right after /stop or /restart: none of the person's prompts waits in any tab of the AI, and
\* no turn of it runs on: after /restart none is open; after /stop an open one has been stopped at its driver.
BlankSlateOf(C, g, l) ==
    l.op \in {"stop", "restart"} =>
        \A u \in TabsOf(AiOf[l.tab]) :
            /\ PersonsIn(C.s[u].q) = 0
            /\ C.s[u].turn = "none" \/ (l.op = "stop" /\ C.s[u].intr = "sent")

\* R2. Of that AI: a /stop or /restart changes nothing of another AI.
OnlyThatAiOf(C, g, l) == ~g.touched

\* R3. Mail from another AI is not given to an AI the person stopped or restarted before the person's own next
\* prompt, and in that prompt's step not before the prompt itself.
HeldMailAfterPersonOf(C, g, l) == ~g.early

\* R3. Held exactly that long: a tab does not wait for the person, and the bus does not hold for the person, once
\* the person has prompted.
HoldOnlyWhileOwedOf(C, g, l) ==
    \A a \in AIs : (C.busAwait[a] \/ C.busStop[a] \/ \E u \in TabsOf(a) : C.s[u].awaitP \/ C.s[u].stopped) => g.owed[a]

\* R3. Once: no message is written to a driver twice. And never lost: a message not yet given is still held or waiting.
HeldMailOnceOf(C, g, l) == \A t \in Tabs : C.o.again[t] = 0
MailNeverLostOf(C, g, l) == ~g.lost

\* R4. Stopped stays stopped: while the person's stop is in force every tab of the AI and the bus say stopped, and
\* (NothingStartsStopped) no step but the person's own starts a driver or opens a turn of it.
StopStaysOf(C, g, l) ==
    \A a \in AIs : g.stopOwed[a] => C.busStop[a] /\ \A u \in TabsOf(a) : C.s[u].stopped /\ ~C.s[u].awaitP
NothingStartsStoppedOf(C, g, l) == ~g.woke

\* R4. After /stop no driver of the AI is left but one whose stopped turn or whose boot is not over: nothing its harness
\* has set for later is there to go off.
StopEndsDriverOf(C, g, l) ==
    \A a \in AIs : (g.stopOwed[a] /\ g.rs[a] = "none") =>
        \A u \in TabsOf(a) : C.s[u].proc = "live" => C.s[u].turn # "none" \/ C.s[u].boot # "ready"

\* A start that waits: there is no driver beside it, and a stopped AI has one only while its restart is starting.
WaitIsRealOf(C, g, l) ==
    \A t \in Tabs : C.s[t].need # "none" => /\ C.s[t].proc = "none" /\ ~C.s[t].closing /\ ~C.s[t].down
                                             /\ C.s[t].stopped => C.s[t].pending
\* No driver of an AI with needs is started but by the answer to the last of them.
OnlyThroughGateOf(C, g, l) == ~g.ungated
\* The person's prompt outlives the start it was for.
PromptKeptOf(C, g, l) == ~g.dropped

TypeOK == TypeOKOf(Cur, ghost, last)
RestartAnswerTrue == RestartAnswerTrueOf(Cur, ghost, last)
RestartPendingIsReal == RestartPendingIsRealOf(Cur, ghost, last)
ReadyIsSeenAlive == ReadyIsSeenAliveOf(Cur, ghost, last)
NoOldDriver == NoOldDriverOf(Cur, ghost, last)
BlankSlateHolds == BlankSlateOf(Cur, ghost, last)
OnlyThatAi == OnlyThatAiOf(Cur, ghost, last)
HeldMailAfterPerson == HeldMailAfterPersonOf(Cur, ghost, last)
HoldOnlyWhileOwed == HoldOnlyWhileOwedOf(Cur, ghost, last)
HeldMailOnce == HeldMailOnceOf(Cur, ghost, last)
MailNeverLost == MailNeverLostOf(Cur, ghost, last)
StopStays == StopStaysOf(Cur, ghost, last)
NothingStartsStopped == NothingStartsStoppedOf(Cur, ghost, last)
StopEndsDriver == StopEndsDriverOf(Cur, ghost, last)
WaitIsReal == WaitIsRealOf(Cur, ghost, last)
OnlyThroughGate == OnlyThroughGateOf(Cur, ghost, last)
PromptKept == PromptKeptOf(Cur, ghost, last)
RefusalKeepsWork == ~ghost.refusalChanged

\* The state without the mark its last step left: out, last and ghost.fresh. No action reads them (After clears out before
\* the operation, Can and GhostNext read neither last nor fresh), so two states with one View have the same steps, to states
\* with one View each: TLC may take them for one (VIEW), and every state it leaves out has a twin it looked at. An
\* invariant that reads only the rest holds of both alike. Those that read the mark are asked of every step instead, also
\* of one that comes to a state seen before: TLC looks at an action property at each step, at an invariant at each new
\* state alone. (Not for liveness, where TLC needs the states themselves.)
View == <<tab, busStop, busAwait, curStop, [ghost EXCEPT !.fresh = Ghost0.fresh]>>
TypeOKStep == [][TypeOK']_vars
RestartAnswerTrueStep == [][RestartAnswerTrue']_vars
ReadyIsSeenAliveStep == [][ReadyIsSeenAlive']_vars
BlankSlateHoldsStep == [][BlankSlateHolds']_vars
HeldMailOnceStep == [][HeldMailOnce']_vars

\* R1, liveness: a restart that is starting ends, ready or failed (under FairSpec: the boot budget passes).
RestartEnds == \A a \in AIs : (ghost.rs[a] = "starting") ~> (ghost.rs[a] # "starting")

=============================================================================
