----------------------------- MODULE AppRestart -----------------------------
(* The person's /stop and /restart of one AI on the v2 server, as the code     *)
(* holds it: the driver session manager (app/drivers), the bus (app/bus), the  *)
(* session cursor (app/sync) and the engine that joins them (app/engine).      *)
(* Beside AppStopHold (the stop alone, one AI, one inbox), which is unchanged. *)
(*                                                                              *)
(* The owner's rules (Glenn; app/common/stop_rule.h and app/drivers/restart.cpp *)
(* carry his words). Each invariant below names the rule it states.             *)
(*   R1  /restart is the full /stop path and then a fresh driver. It is never   *)
(*       refused and never asks. It ends in exactly one of two ways: a fresh    *)
(*       driver that is ready, or a named failure with the AI stopped.          *)
(*   R2  The blank slate: /stop and /restart clear everything of that AI: the   *)
(*       open turn, the queue (the person's queued prompts included), steers.   *)
(*   R3  Mail from other AIs to a stopped AI is held, and is given once, only   *)
(*       after the person's own next prompt. After /restart the fresh driver    *)
(*       waits; the person goes first; held mail then runs once.                *)
(*   R4  Stopped stays stopped: nothing but the person starts a stopped AI.     *)
(*                                                                              *)
(* Two AIs, three tabs (sessions): AI a has a1 and a2, AI b has b1. CodexAIs    *)
(* names the AIs whose harness boots (Codex: initialize, then thread open); a   *)
(* driver of any other harness needs no boot. The person and the outside world  *)
(* act on the tabs of the AIs in Actors; mail comes from the other AI.          *)
(*                                                                              *)
(* One step is one operation of the person's or one outside event, followed by  *)
(* the engine's ticks until nothing changes (Settle): that is what the walk     *)
(* (app/tests/restart_walk.cpp) applies and records, so AppRestartTrace can     *)
(* require each recorded step to be the action here that its operation names.   *)
(* Every action is a function of the state before it: the code decides, the     *)
(* outside world only chooses which event comes next.                           *)
(*                                                                              *)
(* Defects is the set of ways the code as it is departs from the rules; with    *)
(* Defects = {} the model is the rules and every invariant holds. Each name     *)
(* makes the model do what the code does at the lines given beside it, so that  *)
(* (1) TLC shows which invariant that defect breaks and (2) a trace of the      *)
(* code can be checked past a defect already known. When a defect is fixed its  *)
(* name leaves AppRestartTrace.cfg.                                             *)
(*   "KillWithheld"   restart.cpp restart_driver: a session whose blank_slate   *)
(*                    fails (the stop line cannot be written) is neither ended  *)
(*                    nor started; sessions.cpp blank_slate returns the write's *)
(*                    status and ends nothing, for /stop too.                   *)
(*   "LatchOverrides" restart.cpp release_held_for_person, sessions.cpp         *)
(*                    submit_prompt, blank_slate, fail_codex_boot: nothing but  *)
(*                    the fresh driver's own exit ends restart_pending, and at  *)
(*                    Ready it sets await_person whatever the person did since. *)
(*   "ReadyAtFork"    restart.cpp classify_fresh: a driver of a harness that    *)
(*                    does not boot is ready the instant it is spawned.         *)
(*   "PendingHidesExit" sessions.cpp poll_session: it returns while             *)
(*                    restart_pending is set, so the exit of a fresh driver    *)
(*                    that had been seen alive is not taken in: the session    *)
(*                    stays as it was, closing, on a dead driver.              *)
(*   "SiblingKeepsHold" engine.cpp dispatch_window_prompts: after the person's  *)
(*                    prompt was accepted, a failure to write what another tab  *)
(*                    of the AI held leaves the bus and the cursor stopped.     *)
(*                                                                              *)
(* Fault is a reversed witness: one wrong thing, in the model. "EarlyMail": a   *)
(* restart that becomes ready ends the hold as a prompt does. "DeadReady": the  *)
(* fresh driver is dead and the restart is called ready. "OldLive": the old     *)
(* driver outlives the restart. The walk has the same three faults in code      *)
(* (--faulty-KIND), which AppRestartTrace must reject.                          *)
EXTENDS Naturals, Sequences, FiniteSets, TLC

CONSTANTS CodexAIs, Actors, QMax, MailMax, Defects, Fault

AIs == {"a", "b"}
Tabs == {"a1", "a2", "b1"}
AiOf == [t \in Tabs |-> IF t = "b1" THEN "b" ELSE "a"]
TabsOf(a) == {t \in Tabs : AiOf[t] = a}
Codex(t) == AiOf[t] \in CodexAIs
Is(d) == d \in Defects

VARIABLES
    tab,       \* per tab, what the driver session manager and the bus hold of it (TabState below)
    busStop,   \* per AI: BusState.stopped (bus.cpp stop_by_person)
    busAwait,  \* per AI: BusState.await_person (bus.cpp hold_for_person)
    curStop,   \* per AI: the session cursor's stop (session_cursor.h blank_slate, prompted_by_person)
    out,       \* what the last step did, as the host of the drivers saw it (StepOut below)
    last,      \* the last step: [op, tab]
    ghost      \* what the rules need remembered that the code does not hold (Ghost below)

vars == <<tab, busStop, busAwait, curStop, out, last, ghost>>

(* One tab. Beside each field, where the code holds it.                        *)
(*   proc     "live" or "none": the driver process the manager holds, as the   *)
(*            host knows it (Runtime::proc and the process itself). /stop      *)
(*            leaves it live; /restart ends it and starts another.             *)
(*   boot     "ready", "init", "thread": Runtime::codex_boot.                   *)
(*   turn     "none", "person", "peer": SessionSnapshot::open_turn and         *)
(*            open_turn_is_peer.                                               *)
(*   intr     "no", "sent", "unsent": the open turn is one the person stopped  *)
(*            (Runtime::discard_steers_for_turn), and whether its stop line    *)
(*            reached the driver.                                              *)
(*   q        SessionSnapshot::queue: 0 is a prompt of the person's, n > 0 a   *)
(*            prompt carrying n messages of other AIs.                         *)
(*   stopped  SessionSnapshot::stopped_by_person.                              *)
(*   awaitP   SessionSnapshot::await_person.                                   *)
(*   pending  Runtime::restart_pending; seen: Runtime::seen_restart_alive.     *)
(*   down     SessionSnapshot::driver_down.                                    *)
(*   wr       "ok", "closed", "full": whether a line can be written to the     *)
(*            driver (the outside world's: its stdin closed, its queue full).  *)
(*   closing  the driver has exited and the session is not yet reset           *)
(*            (Runtime::closing_since_ms). After the engine's ticks this is    *)
(*            only ever left set by PendingHidesExit.                          *)
(*   stale    drivers of the tab still running that were started before its    *)
(*            AI's latest /restart (the host's count).                         *)
(*   said     the driver has written a line that was read (the host's word).   *)
(*   bh, bq   the bus's messages for the tab: held (MessageStage::Held), and   *)
(*            waiting for a driver to take them (Queued, WakeFailed).          *)
TabState == [proc : {"live", "none"}, boot : {"ready", "init", "thread"},
             turn : {"none", "person", "peer"}, intr : {"no", "sent", "unsent"},
             q : Seq(0..MailMax), stopped : BOOLEAN, awaitP : BOOLEAN,
             pending : BOOLEAN, seen : BOOLEAN, down : BOOLEAN,
             wr : {"ok", "closed", "full"}, closing : BOOLEAN, stale : 0..1, said : BOOLEAN,
             bh : 0..MailMax, bq : 0..MailMax]

(* What one step did. spawned: drivers started, per tab. gave: messages of     *)
(* other AIs written to a driver of the tab for the first time. again: written *)
(* a second time. took: the person's prompt of this step was accepted. wrote:  *)
(* it was written to the tab's driver. pre: of gave, written to the prompt's   *)
(* tab before the prompt was. answer: what a /restart told the person.         *)
StepOut == [spawned : [Tabs -> 0..2], gave : [Tabs -> 0..(2 * MailMax)], again : [Tabs -> 0..1],
            pre : 0..(2 * MailMax), took : BOOLEAN, wrote : BOOLEAN,
            answer : {"none", "ready", "starting", "failed"}]

\* (Functions over the tabs and the AIs are written out as records here, never as [t \in Tabs |-> ...] inside an
\* operator: TLC 1.7.4 keeps such a constructor lazy and evaluates it later in the wrong context.)
Zero == [a1 |-> 0, a2 |-> 0, b1 |-> 0]
NoOut == [spawned |-> Zero, gave |-> Zero, again |-> Zero, pre |-> 0, took |-> FALSE, wrote |-> FALSE,
          answer |-> "none"]

RECURSIVE Sum(_)
Sum(q) == IF q = <<>> THEN 0 ELSE Head(q) + Sum(Tail(q))
PeersOf(q) == SelectSeq(q, LAMBDA n : n > 0)
PersonsIn(q) == Len(SelectSeq(q, LAMBDA n : n = 0))
\* Messages of other AIs for the tab that no driver has been given yet.
Outstanding(x) == x.bh + x.bq + Sum(x.q)

\* The whole state as one record, so that an action is a function of it.
Cur == [s |-> tab, busStop |-> busStop, busAwait |-> busAwait, curStop |-> curStop, o |-> out]

\* F over the tabs of an AI, and over every tab, in the order the manager's map and the engine's poll take them.
OverTabs(F(_, _), C, a) == IF a = "a" THEN F(F(C, "a1"), "a2") ELSE F(C, "b1")
OverAll(F(_, _), C) == F(F(F(C, "a1"), "a2"), "b1")
\* Every tab of the AI replaced by F of it.
EachTab(F(_), C, a) ==
    IF a = "a" THEN [C EXCEPT !.s["a1"] = F(C.s["a1"]), !.s["a2"] = F(C.s["a2"])]
    ELSE [C EXCEPT !.s["b1"] = F(C.s["b1"])]

-----------------------------------------------------------------------------
(* The driver session manager (app/drivers/sessions.cpp, restart.cpp).        *)

\* start_driver: a fresh process; a Codex one starts its boot.
Spawn(C, t) ==
    [C EXCEPT !.s[t].proc = "live", !.s[t].boot = IF Codex(t) THEN "init" ELSE "ready",
              !.s[t].wr = "ok", !.s[t].said = FALSE, !.s[t].down = FALSE,
              !.o.spawned[t] = @ + 1]

\* The process ends and the session is reset (park_stopped_driver or the handle's end, then reset_dead_driver).
Kill(C, t) ==
    [C EXCEPT !.s[t].proc = "none", !.s[t].boot = "ready", !.s[t].turn = "none", !.s[t].intr = "no",
              !.s[t].wr = "ok", !.s[t].said = FALSE, !.s[t].closing = FALSE,
              !.s[t].stale = IF Fault = "OldLive" THEN @ ELSE 0]

\* open_turn_internal with a prompt of the person's (n = 0) or one carrying n messages. "open": written to the
\* driver. "queued": a Codex driver still boots, so the prompt waits in the queue. "fail": the write failed and
\* nothing changed. "refused": the driver is down, or closing.
OpenTurn(C, t, n) ==
    IF C.s[t].down \/ C.s[t].closing THEN [c |-> C, r |-> "refused"]
    ELSE LET C1 == IF C.s[t].proc = "live" THEN C ELSE Spawn(C, t) IN
         IF C1.s[t].boot # "ready"
           THEN [c |-> [C1 EXCEPT !.s[t].q = Append(@, n)], r |-> "queued"]
         ELSE IF C1.s[t].wr # "ok" THEN [c |-> C1, r |-> "fail"]
         ELSE [c |-> [C1 EXCEPT !.s[t].turn = IF n = 0 THEN "person" ELSE "peer",
                                !.o.gave[t] = @ + n],
               r |-> "open"]

\* drain_queue_internal: the queue's oldest prompt opens a turn, unless the session is stopped, down, in a turn,
\* or waits for the person with another AI's prompt at the front.
Drain(C, t) ==
    LET x == C.s[t] IN
    IF x.closing \/ x.q = <<>> \/ x.turn # "none" \/ x.down \/ x.stopped THEN [c |-> C, ok |-> TRUE]
    ELSE IF x.awaitP /\ Head(x.q) > 0 THEN [c |-> C, ok |-> TRUE]
    ELSE LET C1 == IF Codex(t) /\ x.proc # "live" THEN Spawn(C, t) ELSE C IN
         IF C1.s[t].boot # "ready" THEN [c |-> C1, ok |-> TRUE]
         ELSE LET n == Head(x.q)
                  R == OpenTurn([C1 EXCEPT !.s[t].q = Tail(@)], t, n)
              IN IF R.r = "open" THEN [c |-> R.c, ok |-> TRUE]
                 ELSE [c |-> [R.c EXCEPT !.s[t].q = <<n>> \o @], ok |-> FALSE]

\* submit_prompt, the person's: it ends the stop and goes first, ahead of everything that waited. wrote: the
\* prompt was written to the driver (else it waits in the queue, or was not accepted).
SubmitPerson(C, t) ==
    LET x == C.s[t]
        first == x.stopped \/ x.awaitP
        Clear(D) == [D EXCEPT !.s[t].stopped = FALSE, !.s[t].awaitP = FALSE]
    IN
    IF x.turn # "none" \/ x.closing THEN
        IF first THEN [c |-> [Clear(C) EXCEPT !.s[t].q = <<0>> \o @], ok |-> TRUE, wrote |-> FALSE]
        ELSE [c |-> [C EXCEPT !.s[t].q = Append(@, 0)], ok |-> TRUE, wrote |-> FALSE]
    ELSE
        LET C1 == [C EXCEPT !.s[t].down = FALSE] IN
        IF x.q # <<>> /\ (~first \/ Codex(t)) THEN
            LET C2 == IF first THEN [Clear(C1) EXCEPT !.s[t].q = <<0>> \o @]
                      ELSE [C1 EXCEPT !.s[t].q = Append(@, 0)]
                D == Drain(C2, t)
            IN [c |-> IF ~D.ok /\ x.down THEN [D.c EXCEPT !.s[t].down = TRUE] ELSE D.c, ok |-> TRUE,
                \* Written now only if it went to the front and the drain opened its turn.
                wrote |-> first /\ D.c.s[t].turn = "person" /\ Len(D.c.s[t].q) = Len(C2.s[t].q) - 1]
        ELSE
            LET R == OpenTurn(IF first THEN Clear(C1) ELSE C1, t, 0) IN
            IF R.r \in {"open", "queued"} THEN [c |-> R.c, ok |-> TRUE, wrote |-> R.r = "open"]
            ELSE [c |-> [R.c EXCEPT !.s[t].stopped = x.stopped, !.s[t].awaitP = x.awaitP,
                                    !.s[t].down = x.down],
                  ok |-> FALSE, wrote |-> FALSE]

\* end_stop_by_person: the person prompted the AI in another tab; what this tab held goes now.
EndStop(C, t) ==
    IF ~C.s[t].stopped /\ ~C.s[t].awaitP THEN [c |-> C, ok |-> TRUE]
    ELSE Drain([C EXCEPT !.s[t].stopped = FALSE, !.s[t].awaitP = FALSE], t)

EndStopC(C, t) == EndStop(C, t).c

\* Whether the stop line of the tab's open turn can not be written.
StopWriteFails(C, t) == C.s[t].turn # "none" /\ C.s[t].proc = "live" /\ C.s[t].wr # "ok"

\* blank_slate: stopped first; the person's queued prompts dropped, other AIs' kept; the open turn stopped at the
\* harness by its stop line (none is written to a driver that has exited).
BlankSlate(C, t) ==
    LET x == C.s[t]
        sent == x.proc = "live" /\ x.wr = "ok"
    IN [C EXCEPT !.s[t].stopped = TRUE, !.s[t].awaitP = FALSE, !.s[t].q = PeersOf(@),
                 !.s[t].intr = IF x.turn = "none" THEN @ ELSE IF sent \/ @ = "sent" THEN "sent" ELSE "unsent"]

\* (seen says something only of a pending tab; the code leaves it set after a restart is ready, and so does this.)
UnPend(x) == IF x.pending THEN [x EXCEPT !.pending = FALSE, !.seen = FALSE] ELSE x
ClearPending(C, a) == EachTab(UnPend, C, a)

\* fail_pending_restart_group: the restart failed; every tab of the AI stays stopped.
FailedTab(x) == [x EXCEPT !.pending = FALSE, !.seen = FALSE, !.stopped = TRUE, !.awaitP = FALSE]
FailGroup(C, a) == EachTab(FailedTab, C, a)

\* release_held_for_person: the stop ends, and the tab waits for the person.
ReadyTab(x) == [x EXCEPT !.pending = FALSE, !.seen = TRUE, !.stopped = FALSE, !.awaitP = TRUE]
\* For every pending tab of the AI. (Fault EarlyMail: and the hold ends there and then, as a prompt would end it.)
ReleasedTab(x) == IF x.pending THEN ReadyTab(x) ELSE x
Release(C, a) ==
    LET R == EachTab(ReleasedTab, C, a) IN
    IF Fault = "EarlyMail"
      THEN [OverTabs(EndStopC, R, a) EXCEPT !.busStop[a] = FALSE, !.busAwait[a] = FALSE, !.curStop[a] = FALSE]
      ELSE R

\* A restart whose fresh drivers are not yet seen alive: every tab stopped and pending.
StartingTab(x) == [x EXCEPT !.pending = TRUE, !.seen = FALSE, !.stopped = TRUE, !.awaitP = FALSE]

\* observe_pending_restart, the fresh driver seen alive: once every pending tab of the AI has been, they are released.
Seen(C, t) ==
    IF ~C.s[t].pending THEN C
    ELSE LET C1 == [C EXCEPT !.s[t].seen = TRUE]
             a == AiOf[t]
         IN IF \E u \in TabsOf(a) : C1.s[u].pending /\ ~C1.s[u].seen THEN C1 ELSE Release(C1, a)

\* fail_codex_boot (an error reply, a timeout, a boot write that fails, an exit before the thread is ready), and
\* by the rule the same for any fresh driver not seen alive in time. By the rule a restart that waits on this
\* driver has failed (LatchOverrides: the code returns before observe_pending_restart, so the flag stays).
BootFail(C, t) ==
    LET K == [Kill(C, t) EXCEPT !.s[t].down = TRUE] IN
    IF C.s[t].pending /\ ~Is("LatchOverrides") THEN FailGroup(K, AiOf[t]) ELSE K

-----------------------------------------------------------------------------
(* The bus and the cursor (app/bus/bus.cpp, app/sync/session_cursor.h), and   *)
(* the engine's wake sink (app/engine/engine.cpp EngineBusWakeSink::deliver). *)

HoldTab(x) == [x EXCEPT !.bh = x.bh + x.bq, !.bq = 0]

\* cursor blank_slate and bus stop_by_person: stopped, and every message for the AI held.
BusStopAi(C, a) ==
    EachTab(HoldTab, [C EXCEPT !.busStop[a] = TRUE, !.busAwait[a] = FALSE, !.curStop[a] = TRUE], a)

\* bus hold_for_person and cursor prompted_by_person: not stopped, and mail held until the person prompts.
HoldForPerson(C, a) ==
    EachTab(HoldTab, [C EXCEPT !.busStop[a] = FALSE, !.busAwait[a] = TRUE, !.curStop[a] = FALSE], a)

\* bus and cursor prompted_by_person: the hold ends (dispatch then releases what was held).
BusPrompted(C, a) == [C EXCEPT !.busStop[a] = FALSE, !.busAwait[a] = FALSE, !.curStop[a] = FALSE]

\* dispatch_session and the wake sink, for one tab: held while the AI is stopped or awaits the person; else every
\* waiting message goes to the tab's driver as one prompt: a steer of the open turn, a turn of its own, or a
\* prompt in the driver's queue.
BusDispatch(C, t) ==
    LET a == AiOf[t]
        x == C.s[t]
    IN
    IF C.busStop[a] \/ C.busAwait[a] THEN [C EXCEPT !.s[t] = HoldTab(x)]
    ELSE LET n == x.bh + x.bq
             C1 == [C EXCEPT !.s[t].bh = 0, !.s[t].bq = n]
         IN IF n = 0 THEN C1
            ELSE IF x.stopped \/ x.awaitP \/ (x.turn = "none" /\ x.q # <<>> /\ Head(x.q) = 0) THEN C1
            ELSE IF (x.proc # "live" /\ ~x.closing) \/ x.down THEN C1
            ELSE IF x.turn # "none" THEN
                 IF x.intr # "no" \/ x.wr # "ok" \/ x.closing THEN C1
                 ELSE [C1 EXCEPT !.s[t].bq = 0, !.o.gave[t] = @ + n]
            ELSE IF x.closing THEN [C1 EXCEPT !.s[t].bq = 0, !.s[t].q = Append(@, n)]
            ELSE IF x.q # <<>> THEN Drain([C1 EXCEPT !.s[t].bq = 0, !.s[t].q = Append(@, n)], t).c
            ELSE LET R == OpenTurn(C1, t, n) IN
                 IF R.r \in {"open", "queued"} THEN [R.c EXCEPT !.s[t].bq = 0] ELSE R.c

-----------------------------------------------------------------------------
(* The engine's tick (engine.cpp tick_bus): each tab's driver is polled, then *)
(* the bus dispatches; again until nothing changes.                           *)

\* The session of a driver that has exited is reset; a turn it had open leaves it down; what waits in its queue is
\* tried on a fresh driver (poll_session's closing branch).
ExitReset(C, t) ==
    Drain([Kill(C, t) EXCEPT !.s[t].down = C.s[t].down \/ C.s[t].turn # "none"], t).c

\* poll_session with nothing to read: a Codex restart's fresh driver whose boot is done is seen alive; a waiting
\* queue is tried again. A session with no process, or one a restart still waits on, is left alone.
PollTab(C, t) ==
    LET C1 == IF Codex(t) /\ C.s[t].pending /\ C.s[t].proc = "live" /\ C.s[t].boot = "ready"
                THEN Seen(C, t) ELSE C
        x == C1.s[t]
    IN IF x.pending THEN C1
       ELSE IF x.closing THEN ExitReset(C1, t)
       ELSE IF x.proc = "live" /\ x.turn = "none" /\ x.q # <<>> THEN Drain(C1, t).c
       ELSE C1

\* tick_bus: a tab that waits for the person while the bus still says stopped moves the bus to the hold.
TickHold(C, t) ==
    IF C.s[t].awaitP /\ ~C.s[t].stopped /\ C.busStop[AiOf[t]] THEN HoldForPerson(C, AiOf[t]) ELSE C

Round(C) == OverAll(BusDispatch, OverAll(TickHold, OverAll(PollTab, C)))

RECURSIVE SettleN(_, _)
SettleN(C, k) == LET N == Round(C) IN IF N = C \/ k = 0 THEN N ELSE SettleN(N, k - 1)
Settle(C) == SettleN(C, 8)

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
                    \* bus and the cursor stopped when what the other tab held could not be written to its driver).
                    IN IF E.ok \/ ~Is("SiblingKeepsHold") THEN BusPrompted(E.c, a) ELSE E.c

\* /stop in the tab: the blank slate of its AI. By the rule an open turn whose stop line cannot be written is ended
\* with its driver (KillWithheld: the code leaves it running), and a restart still starting is taken back.
DoStop(C, t) ==
    LET a == AiOf[t]
        One(D, u) == IF StopWriteFails(D, u) /\ ~Is("KillWithheld") THEN Kill(BlankSlate(D, u), u)
                     ELSE BlankSlate(D, u)
        C1 == OverTabs(One, BusStopAi(C, a), a)
    IN IF Is("LatchOverrides") THEN C1 ELSE ClearPending(C1, a)

\* /restart in the tab: the blank slate of its AI, then every tab's driver ended and a fresh one started.
\* restart.cpp restart_driver, restart_end_and_start, classify_fresh.
DoRestart(C, t) ==
    LET a == AiOf[t]
        \* KillWithheld: a tab whose stop line cannot be written is neither ended nor started, and the restart fails.
        kept == IF Is("KillWithheld") THEN {u \in TabsOf(a) : StopWriteFails(C, u)} ELSE {}
        \* Fault DeadReady: the fresh driver is dead.
        Fresh(D, u) == IF Fault = "DeadReady" THEN [D EXCEPT !.o.spawned[u] = @ + 1] ELSE Spawn(D, u)
        One(D, u) ==
            LET B == BlankSlate(D, u) IN
            IF u \in kept THEN [B EXCEPT !.s[u].stale = IF B.s[u].proc = "live" THEN 1 ELSE @]
            ELSE LET old == B.s[u].proc = "live"
                     K == [Kill(B, u) EXCEPT !.s[u].pending = FALSE, !.s[u].seen = FALSE, !.s[u].down = FALSE,
                                             !.s[u].stale = IF Fault = "OldLive" /\ old THEN 1 ELSE @]
                 IN Fresh(K, u)
        C1 == OverTabs(One, BusStopAi(C, a), a)
        \* A fresh Codex driver boots. One of any other harness is, by the rule, starting until its first line is
        \* read (ReadyAtFork: the code calls it ready at once).
        \* (Fault DeadReady: and the restart is called ready all the same.)
        starting == Fault # "DeadReady" /\ \E u \in TabsOf(a) : Codex(u) \/ ~Is("ReadyAtFork")
    IN
    IF kept # {} THEN [FailGroup(C1, a) EXCEPT !.o.answer = "failed"]
    ELSE IF starting THEN [EachTab(StartingTab, C1, a) EXCEPT !.o.answer = "starting"]
    ELSE LET C2 == [EachTab(ReadyTab, C1, a) EXCEPT !.o.answer = "ready"]
             C3 == HoldForPerson(C2, a)
         IN IF Fault = "EarlyMail" THEN BusPrompted(OverTabs(EndStopC, C3, a), a) ELSE C3

\* Another AI's message for the tab (bus.cpp send): held if its AI is stopped or awaits the person, or behind an
\* older held one; else waiting, and dispatched.
DoMail(C, t) ==
    LET a == AiOf[t] IN
    IF C.busStop[a] \/ C.busAwait[a] \/ C.s[t].bh > 0
      THEN [C EXCEPT !.s[t].bh = @ + 1]
      ELSE [C EXCEPT !.s[t].bq = @ + 1]

-----------------------------------------------------------------------------
(* The outside world: the driver, and time.                                   *)

\* A line of output from the tab's driver (sessions.cpp poll_session).
DoOut(C, t) == Seen([C EXCEPT !.s[t].said = TRUE], t)

\* The driver ends the open turn (Done): the queue's oldest prompt opens the next (apply_driver_message).
DoDone(C, t) == Drain([C EXCEPT !.s[t].turn = "none", !.s[t].intr = "no", !.s[t].said = TRUE], t).c

\* A Codex boot step answered: initialize, then the thread. The step after initialize is written to the driver;
\* if that write fails the boot has failed.
DoBootOk(C, t) ==
    LET x == C.s[t] IN
    IF x.boot = "init" THEN
        IF x.wr # "ok" THEN BootFail(C, t) ELSE [C EXCEPT !.s[t].boot = "thread", !.s[t].said = TRUE]
    ELSE Seen([C EXCEPT !.s[t].boot = "ready", !.s[t].said = TRUE], t)

DoBootErr(C, t) == BootFail(C, t)

\* The driver process exits on its own (poll_session's closing branch; observe_pending_restart when a restart
\* waits on it). By the rule a restart that waits on this driver has failed. PendingHidesExit: the code says so only
\* of a driver not yet seen alive; one that was seen is left as it is, dead, until the restart is no longer pending.
DoExit(C, t) ==
    LET x == C.s[t] IN
    IF x.pending THEN
        IF Is("PendingHidesExit") /\ x.seen /\ x.boot = "ready"
          THEN [C EXCEPT !.s[t].proc = "none", !.s[t].closing = TRUE, !.s[t].wr = "ok", !.s[t].said = FALSE,
                         !.s[t].stale = 0]
          ELSE FailGroup(Kill(C, t), AiOf[t])
    ELSE IF x.boot # "ready" THEN BootFail(C, t)
    ELSE ExitReset(C, t)

\* The boot budget passes (kCodexBootStepTimeoutMs): every boot still running has failed; by the rule so has every
\* fresh driver of a restart that has not been seen alive.
Unseen(C, t) == C.s[t].proc = "live" /\ (C.s[t].boot # "ready" \/ (C.s[t].pending /\ ~C.s[t].seen))
TimeoutTab(C, t) == IF Unseen(C, t) THEN BootFail(C, t) ELSE C
DoTimeout(C) == OverAll(TimeoutTab, C)

DoWr(C, t, w) == [C EXCEPT !.s[t].wr = w]

-----------------------------------------------------------------------------
(* One step: the operation, then the engine's ticks.                          *)

Ops == {"prompt", "stop", "restart", "mail", "out", "done", "exit", "bootok", "booterr", "timeout",
        "stdinclose", "queuefull", "queuedrain"}

\* What the outside world can do in a state. The walk offers an operation only when this holds.
Can(C, op, t) ==
    LET x == C.s[t]
        up == x.proc = "live"
    IN CASE op = "prompt"     -> Len(x.q) < QMax
         [] op = "stop"       -> TRUE
         [] op = "restart"    -> TRUE
         [] op = "mail"       -> Len(x.q) < QMax /\ Outstanding(x) < MailMax
         [] op = "out"        -> up /\ x.boot = "ready"
         [] op = "done"       -> up /\ x.boot = "ready" /\ x.turn # "none"
         [] op = "exit"       -> up
         [] op = "bootok"     -> up /\ x.boot # "ready"
         [] op = "booterr"    -> up /\ x.boot # "ready"
         [] op = "timeout"    -> \E u \in Tabs : Unseen(C, u)
         [] op = "stdinclose" -> up /\ x.wr # "closed"
         [] op = "queuefull"  -> up /\ x.wr = "ok"
         [] op = "queuedrain" -> up /\ x.wr = "full"

Do(C, op, t) ==
    CASE op = "prompt"     -> DoPrompt(C, t)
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

\* pre: what the step gave the prompt's tab before the person's prompt was written to it. A prompt written at all
\* is written by submit_prompt, before anything else of the step; one that waits, or was not accepted, is behind
\* everything the step gave.
After(C, op, t) ==
    LET N == Settle(Do([C EXCEPT !.o = NoOut], op, t)) IN
    IF op = "prompt" /\ ~N.o.wrote THEN [N EXCEPT !.o.pre = N.o.gave[t]] ELSE N

-----------------------------------------------------------------------------
(* What the rules need remembered. It is computed from the operation and the  *)
(* states before and after it alone, never set by an action, so the same      *)
(* definition judges the model's steps and the code's recorded ones           *)
(* (AppRestartTrace.tla, ObservedSpec).                                       *)
(*   owed      per AI: the person stopped or restarted it and has not         *)
(*             prompted it since (R3: mail waits exactly that long).          *)
(*   stopOwed  per AI: the person's stop is in force (R4): from /stop, or     *)
(*             from /restart until its fresh drivers are ready.               *)
(*   rs        per AI: "none", or where its last /restart is: "starting",     *)
(*             "ready", "failed" (R1).                                        *)
(*   fresh     per AI: its restart became ready in the step just taken.       *)
(*   early, lost, woke, touched: a step broke R3 (mail before the person),    *)
(*             lost a message, started a stopped AI (R4), or changed another  *)
(*             AI than the one stopped or restarted (R2: of that AI).         *)
Ghost == [owed : [AIs -> BOOLEAN], stopOwed : [AIs -> BOOLEAN],
          rs : [AIs -> {"none", "starting", "ready", "failed"}], fresh : [AIs -> BOOLEAN],
          early : BOOLEAN, lost : BOOLEAN, woke : BOOLEAN, touched : BOOLEAN]

Ghost0 == [owed |-> [a |-> FALSE, b |-> FALSE], stopOwed |-> [a |-> FALSE, b |-> FALSE],
           rs |-> [a |-> "none", b |-> "none"], fresh |-> [a |-> FALSE, b |-> FALSE],
           early |-> FALSE, lost |-> FALSE, woke |-> FALSE, touched |-> FALSE]

GaveAi(N, a) == IF a = "a" THEN N.o.gave["a1"] + N.o.gave["a2"] ELSE N.o.gave["b1"]
OutstandingAi(C, a) == IF a = "a" THEN Outstanding(C.s["a1"]) + Outstanding(C.s["a2"]) ELSE Outstanding(C.s["b1"])
IsReady(N, a) == \A u \in TabsOf(a) : ~N.s[u].stopped /\ N.s[u].awaitP /\ ~N.s[u].pending
AnyPending(N, a) == \E u \in TabsOf(a) : N.s[u].pending

\* g after the step (op, t) that took the state C to N.
GhostNext(g, op, t, C, N) ==
    LET me == AiOf[t]
        person == op \in {"prompt", "stop", "restart"}
        Rs(a) ==
            IF person /\ a = me THEN
                IF op = "restart" THEN N.o.answer
                ELSE IF op = "stop" THEN "none"
                ELSE IF N.o.took THEN "none" ELSE g.rs[a]
            ELSE IF g.rs[a] = "starting" /\ ~AnyPending(N, a)
                   THEN IF IsReady(N, a) THEN "ready" ELSE "failed"
            ELSE g.rs[a]
        Owed(a) ==
            IF person /\ a = me THEN (IF op = "prompt" THEN g.owed[a] /\ ~N.o.took ELSE TRUE)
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
               ELSE GaveAi(N, a) > 0
        Lost(a) ==
            OutstandingAi(C, a) + (IF op = "mail" /\ a = me THEN 1 ELSE 0) # OutstandingAi(N, a) + GaveAi(N, a)
        Woke(a) ==
            /\ g.stopOwed[a]
            /\ ~(person /\ a = me)
            /\ \E u \in TabsOf(a) : N.o.spawned[u] > 0 \/ (C.s[u].turn = "none" /\ N.s[u].turn # "none")
        Touched(a) ==
            /\ op \in {"stop", "restart"} /\ a # me
            /\ \/ \E u \in TabsOf(a) : N.s[u] # C.s[u] \/ N.o.spawned[u] > 0 \/ N.o.gave[u] > 0
               \/ N.busStop[a] # C.busStop[a] \/ N.busAwait[a] # C.busAwait[a] \/ N.curStop[a] # C.curStop[a]
        Fresh(a) == Rs(a) = "ready" /\ (g.rs[a] = "starting" \/ (op = "restart" /\ a = me))
    IN [owed |-> [a |-> Owed("a"), b |-> Owed("b")], stopOwed |-> [a |-> StopOwed("a"), b |-> StopOwed("b")],
        rs |-> [a |-> Rs("a"), b |-> Rs("b")], fresh |-> [a |-> Fresh("a"), b |-> Fresh("b")],
        early |-> g.early \/ \E a \in AIs : Early(a),
        lost |-> g.lost \/ \E a \in AIs : Lost(a),
        woke |-> g.woke \/ \E a \in AIs : Woke(a),
        touched |-> g.touched \/ \E a \in AIs : Touched(a)]

-----------------------------------------------------------------------------
\* Every tab starts with a driver just started (a Codex one booting), nothing open, nothing held.
Tab0(t) == [proc |-> "live", boot |-> IF Codex(t) THEN "init" ELSE "ready", turn |-> "none",
            intr |-> "no", q |-> <<>>, stopped |-> FALSE, awaitP |-> FALSE, pending |-> FALSE,
            seen |-> FALSE, down |-> FALSE, wr |-> "ok", closing |-> FALSE, stale |-> 0, said |-> FALSE,
            bh |-> 0, bq |-> 0]

Init ==
    /\ tab = [a1 |-> Tab0("a1"), a2 |-> Tab0("a2"), b1 |-> Tab0("b1")]
    /\ busStop = [a |-> FALSE, b |-> FALSE]
    /\ busAwait = [a |-> FALSE, b |-> FALSE]
    /\ curStop = [a |-> FALSE, b |-> FALSE]
    /\ out = NoOut
    /\ last = [op |-> "init", tab |-> "a1"]
    /\ ghost = Ghost0

\* The step (op, t).
Step(op, t) ==
    /\ Can(Cur, op, t)
    /\ LET N == After(Cur, op, t) IN
        /\ tab' = N.s
        /\ busStop' = N.busStop
        /\ busAwait' = N.busAwait
        /\ curStop' = N.curStop
        /\ out' = N.o
        /\ last' = [op |-> op, tab |-> t]
        /\ ghost' = GhostNext(ghost, op, t, Cur, N)

Next ==
    \/ \E op \in Ops \ {"timeout"}, t \in Tabs : AiOf[t] \in Actors /\ Step(op, t)
    \/ Step("timeout", "a1")

Spec == Init /\ [][Next]_vars
\* The boot budget does pass: weak fairness of the timeout step. It is written out with the step's own enabling
\* condition and its mark in last (a timeout step always changes the state), because TLC 1.7.4 evaluates
\* ENABLED Step(...) without remembering Settle's intermediate states and does not finish.
TimeoutCan == Can(Cur, "timeout", "a1")
FairSpec == Spec /\ ([]<>(~TimeoutCan) \/ []<>(last.op = "timeout"))

-----------------------------------------------------------------------------
(* The invariants, each over a state record, the ghost and the last step, so  *)
(* that AppRestartTrace can state them of the code's recorded states too.     *)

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
\* a live fresh driver and is still stopped. So "starting" can only end ready or failed, and (RestartEnds) it does.
RestartPendingIsRealOf(C, g, l) ==
    /\ \A a \in AIs : g.rs[a] = "starting" => AnyPending(C, a)
    /\ \A t \in Tabs : C.s[t].pending => C.s[t].proc = "live" /\ C.s[t].stopped /\ ~C.s[t].awaitP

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

\* R1, liveness: a restart that is starting ends, ready or failed (under FairSpec: the boot budget passes).
RestartEnds == \A a \in AIs : (ghost.rs[a] = "starting") ~> (ghost.rs[a] # "starting")

=============================================================================
