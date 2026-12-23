--------------------------- MODULE AppUpgradeDrain ---------------------------
(***************************************************************************)
(* Swap row 3.10 (t-sp-upgrade-keeps): an upgrade's drain                  *)
(* (app/drivers/upgrade_drain.h, UpgradeDrain::ask, asked by the engine's  *)
(* save_handover each time core asks for the build's handover), as         *)
(* v1.0.80's drain (src/server/drain.h).                                   *)
(*                                                                         *)
(* A session holds work while a turn is open, a background agent runs or   *)
(* its harness said it is busy with no turn open (the driver's busy line,  *)
(* SessionSnapshot::harness_busy; v1 harnessBusy_ in holdsWork)            *)
(* (DriverSessionManager::upgrade_work). A drain only sets a deadline (v1  *)
(* server.cpp:1591-1598): while work is held an ask stops nothing and      *)
(* answers wait, or withdrawn at or past the deadline, which ends the      *)
(* drain. With no work held, the quiet point, it ends every idle driver    *)
(* gently, as v1's endQuietly (stop_idle_for_upgrade: its record written   *)
(* first, then its input closed; work "ending" until it exits) and answers *)
(* wait; once none runs it answers handover, which ends the drain too. A   *)
(* quiet stop whose record cannot be written stops nothing (any subset of *)
(* the stops may fail), and the ask waits. A drain past its deadline that  *)
(* nobody asked about for a whole drain is over: the next ask starts a new *)
(* one. After a handover the application layer may still refuse to hand   *)
(* over (HandoverLost): the build serves on, with no drain running.        *)
(*                                                                         *)
(* Fault names a reversed witness: "waitsonidle" (v2 before the row: an    *)
(* idle live driver is a reason to wait and is never stopped),             *)
(* "nodeadline" (never withdrawn), "stopsbusy" (a working driver stopped   *)
(* too, its turn cut), "marksdown" (an idle driver stopped as a crash),    *)
(* "keepslive" (a driver that exits keeps its live mark, for the next      *)
(* build to read as a crash), "stopsearly" (idle drivers ended at every    *)
(* ask, before the quiet point), "keepsdeadline" (a handover leaves the    *)
(* drain's deadline for the next drain to inherit), "ignoresbusy" (a       *)
(* harness busy with no turn open taken for idle, and ended at the quiet   *)
(* point: its work cut).                                                   *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Sessions, MaxTime, Limit, Fault

ASSUME Fault \in {"none", "waitsonidle", "nodeadline", "stopsbusy", "marksdown", "keepslive", "stopsearly",
                  "keepsdeadline", "ignoresbusy"}
ASSUME MaxTime \in Nat /\ Limit \in Nat /\ Limit >= 1

VARIABLES
    clock,      \* the engine's bus clock, in the walk's ticks
    alive,      \* [s -> BOOLEAN]: a driver process runs (SessionSnapshot::driver_alive)
    work,       \* [s -> {"none", "turn", "agent", "busy", "ending"}]: open_turn != 0, else child_count > 0, else its
                \* input closed by the drain and not yet reaped (upgrade_work kUpgradeWorkEnding), else harness_busy,
                \* else none
    live,       \* [s -> BOOLEAN]: the durable live mark (SessionSnapshot::durable_live)
    down,       \* [s -> BOOLEAN]: SessionSnapshot::driver_down
    owed,       \* [s -> 0..1]: SessionSnapshot::return_owed != 0
    deadline,   \* UpgradeDrain::deadline_ms in ticks; 0: no drain runs
    lastAsk,    \* the clock at the last ask (UpgradeDrain's last_ask_ms)
    verdict,    \* the last ask's answer: "none", "wait", "withdrawn", "handover"
    cut,        \* history: work was stopped by an ask
    idleWait,   \* history: an ask answered wait or withdrawn with no work held
    lateWait,   \* history: an ask answered wait at or past its deadline
    earlyStop   \* history: an ask stopped a driver before the quiet point

vars == <<clock, alive, work, live, down, owed, deadline, lastAsk, verdict, cut, idleWait, lateWait, earlyStop, lastAsk>>

Handed == verdict = "handover"
Idle(s) == work[s] = "none"

TypeOK ==
    /\ clock \in 0..MaxTime
    /\ alive \in [Sessions -> BOOLEAN]
    /\ work \in [Sessions -> {"none", "turn", "agent", "busy", "ending"}]
    /\ live \in [Sessions -> BOOLEAN]
    /\ down \in [Sessions -> BOOLEAN]
    /\ owed \in [Sessions -> 0..1]
    /\ deadline \in 0..(MaxTime + Limit)
    /\ lastAsk \in 0..MaxTime
    /\ verdict \in {"none", "wait", "withdrawn", "handover"}
    /\ cut \in BOOLEAN /\ idleWait \in BOOLEAN /\ lateWait \in BOOLEAN /\ earlyStop \in BOOLEAN

Init ==
    /\ clock = 0
    /\ alive = [s \in Sessions |-> FALSE]
    /\ work = [s \in Sessions |-> "none"]
    /\ live = [s \in Sessions |-> FALSE]
    /\ down = [s \in Sessions |-> FALSE]
    /\ owed = [s \in Sessions |-> 0]
    /\ deadline = 0
    /\ lastAsk = 0
    /\ verdict = "none"
    /\ cut = FALSE /\ idleWait = FALSE /\ lateWait = FALSE /\ earlyStop = FALSE

\* A prompt: it starts the session's driver if none runs (open_turn_internal) and opens a turn.
Prompt(s) ==
    /\ ~Handed /\ Idle(s) /\ ~down[s]
    /\ alive' = [alive EXCEPT ![s] = TRUE]
    /\ live' = [live EXCEPT ![s] = TRUE]
    /\ work' = [work EXCEPT ![s] = "turn"]
    /\ UNCHANGED <<clock, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, lastAsk>>

\* The turn ends; with agentLeft a background agent it started runs on.
EndTurn(s, agentLeft) ==
    /\ ~Handed /\ work[s] = "turn"
    /\ work' = [work EXCEPT ![s] = IF agentLeft THEN "agent" ELSE "none"]
    /\ UNCHANGED <<clock, alive, live, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, lastAsk>>

AgentEnds(s) ==
    /\ ~Handed /\ work[s] = "agent"
    /\ work' = [work EXCEPT ![s] = "none"]
    /\ UNCHANGED <<clock, alive, live, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, lastAsk>>

\* The driver's busy line with no turn open (proto::Busy true): its harness works on of its own.
BusyLine(s) ==
    /\ ~Handed /\ alive[s] /\ Idle(s)
    /\ work' = [work EXCEPT ![s] = "busy"]
    /\ UNCHANGED <<clock, alive, live, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, lastAsk>>

\* Its busy line false: the harness's own work is over.
BusyEnds(s) ==
    /\ ~Handed /\ work[s] = "busy"
    /\ work' = [work EXCEPT ![s] = "none"]
    /\ UNCHANGED <<clock, alive, live, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, lastAsk>>

Tick ==
    /\ ~Handed /\ clock < MaxTime
    /\ clock' = clock + 1
    /\ UNCHANGED <<alive, work, live, down, owed, deadline, verdict, cut, idleWait, lateWait, earlyStop, lastAsk>>

\* The driver the drain ended exits (or is ended at v1's endGrace) and is reaped quietly.
Exits(s) ==
    /\ ~Handed /\ work[s] = "ending"
    /\ alive' = [alive EXCEPT ![s] = FALSE]
    /\ live' = [live EXCEPT ![s] = IF Fault = "keepslive" THEN live[s] ELSE FALSE]
    /\ work' = [work EXCEPT ![s] = "none"]
    /\ UNCHANGED <<clock, down, owed, deadline, lastAsk, verdict, cut, idleWait, lateWait, earlyStop>>

\* The application layer refuses the handover after the drain answered it (L6: the frame does not encode): the build
\* serves on, with no drain running.
HandoverLost ==
    /\ Handed
    /\ verdict' = "none"
    /\ UNCHANGED <<clock, alive, work, live, down, owed, deadline, lastAsk, cut, idleWait, lateWait, earlyStop>>

Busy(s) == work[s] \in {"turn", "agent", "busy"}

\* One ask of the drain (UpgradeDrain::ask), in which the record writes of the drivers in failed fail (a failed write
\* stops nothing). A trace names failed (the walk fails none), so a trace check takes one branch.
AskWith(failed) ==
    LET stale == deadline # 0 /\ clock >= deadline /\ clock - lastAsk >= Limit
        d == IF deadline = 0 \/ stale THEN clock + Limit ELSE deadline
        cutSet == IF Fault = "stopsbusy" THEN {s \in Sessions : Busy(s)} ELSE {}
        ignored == IF Fault = "ignoresbusy" THEN {s \in Sessions : work[s] = "busy"} ELSE {}
        idleAlive == {s \in Sessions : alive[s] /\ (Idle(s) \/ s \in ignored)}
        busy == ({s \in Sessions : Busy(s)} \ (cutSet \cup ignored)) \cup
                (IF Fault = "waitsonidle" THEN idleAlive ELSE {})
        toClose == IF Fault = "waitsonidle" THEN {}
                   ELSE IF busy = {} \/ Fault = "stopsearly" THEN idleAlive
                   ELSE {}
    IN
    /\ ~Handed
    /\ failed \subseteq toClose
    /\ LET closed == toClose \ failed
           crashed == cutSet \cup (IF Fault = "marksdown" THEN closed ELSE {})
           nowEnding == closed \ crashed
           v == IF busy # {} THEN (IF Fault # "nodeadline" /\ clock >= d THEN "withdrawn" ELSE "wait")
                ELSE IF failed # {} \/ nowEnding # {} \/ \E s \in Sessions : work[s] = "ending" THEN "wait"
                ELSE "handover"
        IN
        /\ alive' = [s \in Sessions |-> alive[s] /\ s \notin crashed]
        /\ work' = [s \in Sessions |-> IF s \in crashed THEN "none" ELSE IF s \in nowEnding THEN "ending" ELSE work[s]]
        /\ live' = [s \in Sessions |-> IF s \in crashed THEN FALSE ELSE live[s]]
        /\ down' = [s \in Sessions |-> down[s] \/ s \in crashed]
        /\ owed' = [s \in Sessions |-> IF s \in crashed THEN 1 ELSE owed[s]]
        /\ verdict' = v
        /\ deadline' = IF v = "withdrawn" \/ (v = "handover" /\ Fault # "keepsdeadline") THEN 0 ELSE d
        /\ lastAsk' = clock
        /\ cut' = (cut \/ cutSet # {} \/ (closed \cap ignored) # {})
        /\ idleWait' = (idleWait \/ (v \in {"wait", "withdrawn"} /\ \A s \in Sessions : ~Busy(s) /\
                                     (idleAlive \ toClose) # {}))
        /\ lateWait' = (lateWait \/ (v = "wait" /\ busy # {} /\ clock >= d))
        /\ earlyStop' = (earlyStop \/ (busy # {} /\ closed # {}))
        /\ UNCHANGED clock

\* Any ask: any of the quiet stops it would make may fail.
Ask == \E failed \in SUBSET Sessions : AskWith(failed)

Next ==
    \/ \E s \in Sessions : Prompt(s) \/ EndTurn(s, FALSE) \/ EndTurn(s, TRUE) \/ AgentEnds(s) \/ Exits(s)
    \/ \E s \in Sessions : BusyLine(s) \/ BusyEnds(s)
    \/ Tick
    \/ Ask
    \/ HandoverLost

Spec == Init /\ [][Next]_vars

\* Nothing at work is stopped, and the build hands over only with no work held (v1 Handover.tla NeverCutsWork).
NeverCutsWork == ~cut /\ (Handed => \A s \in Sessions : Idle(s))
\* A drain waits only for work: never on an idle driver (the row).
WaitsOnlyForWork == ~idleWait
\* A drain stops nothing before its quiet point: it only sets a deadline (v1 server.cpp:1591-1598).
StopsOnlyAtQuietPoint == ~earlyStop
\* A drain never waits past its deadline: it is withdrawn there (v1 drain.h Withdraw).
WithdrawnAtDeadline == ~lateWait
\* A stop for the upgrade is quiet: not down, nothing owed (v1 endQuietly).
QuietStop == \A s \in Sessions : ~down[s] /\ owed[s] = 0
\* The handover leaves no driver running and no live mark for the next build to read as a crash.
HandoverClean == Handed => \A s \in Sessions : ~alive[s] /\ ~live[s]
\* A handover ends the drain: the next drain starts a new deadline, never inherits this one.
DeadlineClearedOnHandover == Handed => deadline = 0
\* Work has a driver: a session holds work only while its driver runs.
WorkHasDriver == \A s \in Sessions : ~Idle(s) => alive[s]
=============================================================================
