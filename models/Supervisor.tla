----------------------------- MODULE Supervisor -----------------------------
(***************************************************************************)
(* The driver supervisor (src/server/supervisor.h): what nexus-server does *)
(* with one session's driver process. It starts a driver when a prompt    *)
(* waits and none is alive, writes each prompt to it once as the next turn *)
(* number, gathers its replies into the tab, stops a turn, and ends a      *)
(* driver that breaks the protocol, goes silent where a deadline applies,  *)
(* or exits.                                                              *)
(*                                                                         *)
(* The driver is the environment: at any step it may write any message,    *)
(* for any turn near the open one, a line the server refuses, close its     *)
(* output, or exit. Time is abstract: Timeout is a deadline passing, and is *)
(* enabled only where the supervisor keeps one (waiting for hello, for a    *)
(* stop's done, and the grace periods while ending a driver). There is no   *)
(* deadline on a working turn.                                             *)
(*                                                                         *)
(* The person also queues prompts for later (Command-Enter): the tab's     *)
(* queue, apart from the transcript. When no turn is open, no prompt waits  *)
(* and starting is not held back, the oldest queued prompt leaves the queue *)
(* and joins the waiting prompts (shown as the person's entry): one per     *)
(* turn, oldest first, each once.                                          *)
(*                                                                         *)
(* The supervisor's state is one record, s. Its fields next, open, waiting, *)
(* queue and session are durable (the store): each step's effects and durable *)
(* state are committed in one store step before its commands are carried   *)
(* out, so a step here is atomic, and Restart (the server ended, by a      *)
(* crash or a stop, and started again) keeps exactly those fields. The     *)
(* driver of a server that crashed reads the end of its input and exits    *)
(* (the protocol): it is gone after Restart.                              *)
(*                                                                         *)
(* Ghosts, for the properties: written (every send written, [p, t]), fate  *)
(* (what became of each prompt), fx (the entries the last step appended to *)
(* the tab, each [k, t, p]: "P" the person's prompt p, "F" the AI's    *)
(* text of turn t, "T" a tool line, "E" an error notice of the turn, "K"   *)
(* the turn stopped, "X" the turn cut short, "C" a compaction that ended  *)
(* ok (Compaction.tla), "N" any other notice) and                          *)
(* resumed (the --resume the last start was given, "" for none), stops    *)
(* (the turn of every stop written to a driver, in order) and asked (the  *)
(* step was the person's stop).                                            *)
(*                                                                         *)
(* A stop ends what runs when it arrives: the open turn (a stop written to *)
(* the driver), or, while the driver starts, the turn about to begin (its  *)
(* prompt leaves the waiting prompts, never written). One that finds the   *)
(* turn already stopping, or nothing running, changes nothing: no stop is  *)
(* kept for a later turn.                                                  *)
(*                                                                         *)
(* The session's model and effort (its setting, a record of the two; ""   *)
(* is the harness's default) and its account are the person's to change   *)
(* at any time (SetSetting, SetAccount). A driver starts on the session's  *)
(* setting as it is then (--model and --effort, each field it has), so a   *)
(* driver started again changes no model after its start, which the       *)
(* harness would show as the person's /model; told is what it has been    *)
(* told since. Before a send, a                                            *)
(* settings line gives it each field where the session's differs, which it *)
(* applies from that send on (docs/driver-protocol.md): so a change        *)
(* applies from the next turn and never to a turn in progress. A settings  *)
(* line cannot put a field back to the default (an empty field stays as it *)
(* is), so a driver told a field the session has since cleared is ended,   *)
(* as is one whose account is no longer the session's: once no turn is     *)
(* open, quietly, never counted as a failed start, and the next prompt     *)
(* starts one on the defaults under the session's account. The ghost drv   *)
(* is the account the driver alive was started under; each send written   *)
(* records the setting the driver runs it with.                            *)
(*                                                                         *)
(* The session's place is its AI's instance: a directory (dir) and     *)
(* whether it is on this machine (here), changed by edits (SetPlace). A    *)
(* driver started in another directory (the ghost ddir), or any driver     *)
(* while the instance is elsewhere, is ended like one under an old account; *)
(* while elsewhere no driver starts and nothing queued is taken. The        *)
(* harness session id is durable with its directory (sdir) and account    *)
(* (owner). A start in another directory or under another account drops   *)
(* it and starts afresh, owing (summary, durable) the conversation's       *)
(* summary to the first send, which carries it (each send's sum).          *)
(*                                                                         *)
(* The session's AI may be taken out of ais.json by a reload       *)
(* (RemoveAI) and put back (AddBack); absent says it is out. Taken     *)
(* out, what runs is stopped as the person's stop stops it (a stop written *)
(* for the open turn, which ends at its done or is cut at the stop's       *)
(* deadline) and the driver is ended: a starting one at once, quietly, an  *)
(* idle one by Retire, a stopping one once its turn ends. While it is out  *)
(* no driver starts, no prompt is sent (the server refuses it first) and   *)
(* nothing queued is taken: the waiting prompts and the queue are kept,    *)
(* across restarts too, and go on once it is back. rm counts the removals  *)
(* (MaxRemovals bounds them) and the ghost removing marks the step.         *)
(*                                                                         *)
(* A server may also start holding no AIs list at all: its committed  *)
(* files do not read (RestartUnknown). Then whether the AI is in it is *)
(* unknown (known is FALSE), and unknown reads as out: absent, so nothing  *)
(* runs, nothing is sent and nothing queued is taken, and the prompts are  *)
(* kept. The first list applied after that (Learn) says, from itself      *)
(* alone, whether the AI is in or out: it is never diffed against an  *)
(* empty list that would read as "it was out, and is back".                *)
(*                                                                         *)
(* A server that stops (Shutdown) or crashes while the AI works tells the *)
(* next server so (mark, durable, the code's DriverState::working: a turn *)
(* open, child agents or the harness's own work its driver reports       *)
(* (agents, busy), or a recovery owed for work). While the server runs the *)
(* code keeps that mark continuously (MarkOf); a crash leaves it as it was, *)
(* a stop keeps it as it was at the stop. The next server's start          *)
(* (Restarted) puts its own prompt, "The session was interrupted. Please   *)
(* continue", first among the waiting prompts, as a system prompt that    *)
(* shows nothing (the driver's wake is one too), and clears the mark in    *)
(* the same step: one prompt per stop, only                                *)
(* for an AI that was working, never for a driver's own exit. Its prompt  *)
(* ids are Resumes, one per restart (the restart's number, negated).     *)
(*                                                                         *)
(* A session that breaks while the server runs recovers by itself          *)
(* (src/server/supervisor.h kMaxRecoveries). A driver that fails (Abandon: *)
(* it exits, breaks the protocol or misses a deadline) or a turn that ends *)
(* in an error the driver reported (errored, at Close) is owed a recovery  *)
(* (owe; owework when the AI was working), unless the server is stopping   *)
(* or the window's recoveries are spent (rec, at most MaxRecoveries). The  *)
(* failure shows down in its own step and while its recovery is owed,     *)
(* never busy (Glenn, 2026-11-29: "if the session is broken, just make the *)
(* cursor red. the end."; BrokenNeverBusy; witness WSupOwedBusy, the code  *)
(* of 2026-11-30 to 2026-12-04). Recover is the backoff passing:           *)
(* with no driver or an idle one, and starting not held back, the failure  *)
(* shown is cleared; working, the AI is also told to go on (the server's   *)
(* prompt, first among the waiting prompts, as a system prompt)           *)
(* and an idle driver is ended quietly, so that a fresh one resumes the    *)
(* harness session. A turn that opens settles what is owed.                *)
(* ForgetRecoveries is the window passing with the AI well: rec goes back  *)
(* to 0. rcs counts the recoveries of a behaviour (MaxRecovered bounds     *)
(* them, for TLC); their prompt ids are Recovers. In memory only: a        *)
(* restart starts with none owed. Recovering is TRUE; the witness          *)
(* WSupBrokenStays replaces it. A recovery owed for work is durable work   *)
(* all the same (OwedWork): a stop keeps the mark for it, and a restart    *)
(* tells the AI to go on (OwedWorkSurvives; witness WSupOwedWorkLost).     *)
(*                                                                         *)
(* A system prompt (the server's, and the driver's wake, which this spec   *)
(* leaves to models/RpcWake.tla) is sent to the AI and its turn shows, and *)
(* nothing shows it as the person's entry or as a notice (Glenn,           *)
(* 2026-11-30: "standardize this so it follows the other pass \"Please    *)
(* continue\""): NoSystemPromptAsPerson. ShowsSystemPrompt is FALSE; the  *)
(* witness WSupResumeAsPerson replaces it with TRUE, the code before.      *)
(*                                                                         *)
(* A driver reports child agents (agents) and work of its harness's own    *)
(* (busy) that may outlive a turn (docs/driver-protocol.md, "Waking the    *)
(* AI"). While either runs the AI shows working (agents) or busy, and a    *)
(* person's stop with no turn open stops the last turn, which ends them:   *)
(* a stop written for no open turn, the step's astop (AgentStopForLast). *)
(* AgentReports says whether an instance takes the reports.                *)
(*                                                                         *)
(* A usage or model limit the open turn reports may hand its work to the   *)
(* account selected since (a usage limit with another account selected; a  *)
(* model limit always): the text so far is kept, the turn's prompt becomes *)
(* the continuation (cont, durable), the driver is ended quietly, and the  *)
(* continuation is written again as a new turn once a driver can take it,  *)
(* before anything waiting (Supervisor::receive, writeNext). A model limit *)
(* on the same account waits for the person's choice (pend; LimitChoice.tla*)
(* is that choice's model), and a continuation whose account already hit   *)
(* its limit on it (exh) waits for another (Awaiting). The turn that       *)
(* carries it, a cut, or the person's stop ends it. So a prompt is written *)
(* again only after a limit: once more for each (AtMostOnce, with the      *)
(* ghost lims). LimitReports says whether an instance takes the reports;   *)
(* the rotation to another account and the person's choice are the hub's  *)
(* and Drivers' (CreditHandoff.tla, LimitChoice.tla), not this spec's.     *)
(***************************************************************************)
EXTENDS Integers, Sequences, FiniteSets

CONSTANTS
    Prompts,          \* how many prompts the person sends, numbered 1..Prompts
    MaxWaiting,       \* an instance bound only, to keep the check finite: the person sends or queues no more while
                      \* this many wait or are queued. The code holds any number (Glenn, 2026-11-30), refusing none
    MaxFailedStarts,  \* consecutive failed starts before the supervisor stops starting drivers
    MaxRestarts,      \* how many times the server restarts in a behaviour
    Sessions,         \* the harness session ids a driver may report
    Models,           \* the models the person may choose, besides "" (the harness's default)
    Efforts,          \* the efforts the person may choose, besides ""
    Accounts,         \* the accounts the person may choose ("" is the default)
    Dirs,             \* the directories the session's instance may move to ("" is where it starts)
    MaxSwitches,      \* how many times the person changes the setting, the account or the place, in all
    MaxRemovals,      \* how many times the session's AI is taken out of ais.json
    MaxRecoveries,    \* recoveries of a broken session within one window (the code's kMaxRecoveries); 0, none
    MaxRecovered,     \* recoveries in a behaviour, in all (a bound for TLC; the code has none)
    MaxAdopts         \* swaps that adopt the driver alive into a newer build, in a behaviour (0: none)

ASSUME MaxWaiting >= 1 /\ MaxFailedStarts >= 1 /\ MaxRecoveries \in Nat /\ MaxRecovered \in Nat /\
       MaxAdopts \in Nat

VARIABLES
    s,          \* the supervisor, with its ghosts
    sent,       \* how many prompts the person has sent
    restarts,   \* how many times the server restarted
    switches    \* how many times the person changed the setting or the account

vars == <<s, sent, restarts, switches>>

Settings == [m : Models \cup {""}, e : Efforts \cup {""}]
Default == [m |-> "", e |-> ""]

Phases == {"none", "starting", "idle", "working", "stopping", "ending"}
Stages == {"none", "closed", "termed", "killed"}   \* while ending: input closed, then TERM sent, then KILL sent
Fates == {"unsent", "queued", "waiting", "open", "answered", "cut"}
Kinds == {"P", "F", "T", "E", "K", "X", "C", "N"}
TurnKinds == {"F", "T", "E", "K", "X"}
Billings == {"subscription", "api-key", "none"}
Outcomes == {"ok", "stopped", "error"}
E(k, t, p) == [k |-> k, t |-> t, p |-> p]
\* The server's own prompts, each "The session was interrupted. Please continue": the one restart r writes is -r.
Resumes == {0 - r : r \in 1 .. MaxRestarts}
ResumeOf(r) == 0 - r
\* The same prompt written by the server's own stop of a turn under a limit tightened by the change numbered k
\* (switches; LimitSet): after every restart's (Glenn, 2026-11-30: "We aim not to interrupt AIs, and when we do, ask
\* them to please continue.").
LimitStops == {0 - (MaxRestarts + k) : k \in 1 .. MaxSwitches}
LimitStopOf(k) == 0 - (MaxRestarts + k)
\* The server's prompt to go on after the person's switch of account numbered k (switches; Switched), "Switched to
\* another account. Please continue" in the code (kSwitchedPrompt): the id of change k, as a limit stop's is, since the
\* change numbered k is one or the other. Never waiting while a turn is open (it is put only with none open and nothing
\* waiting), so TakesBack and PersonStopNotResumed, which read LimitStops, never meet one.
SwitchOf(k) == LimitStopOf(k)
\* The same prompt written by the recovery numbered k (rcs): after every limit stop's.
Recovers == {0 - (MaxRestarts + MaxSwitches + k) : k \in 1 .. MaxRecovered}
RecoverOf(k) == 0 - (MaxRestarts + MaxSwitches + k)
ServerPrompts == Resumes \cup LimitStops \cup Recovers

\* Whether an instance takes the driver's reports of child agents and its harness's own work (AgentReports), and of
\* usage and model limits (LimitReports, at most MaxLimitReports of them): TRUE here, and the trace's; the instances
\* that spend their states on something else replace them with MCSupervisor's NoReports. The same for its harness's
\* compactions (CompactionReports): their own rules are Compaction.tla's; here only the entry an ok end appends.
AgentReports == TRUE
LimitReports == TRUE
CompactionReports == TRUE
MaxLimitReports == 1000

Init ==
    /\ sent = 0
    /\ restarts = 0
    /\ switches = 0
    /\ s = [phase |-> "none", stage |-> "none", open |-> 0, prompt |-> 0, next |-> 1, waiting |-> <<>>,
            queue |-> <<>>, session |-> "", gathered |-> FALSE, finished |-> FALSE, failed |-> 0, blocked |-> FALSE,
            nocred |-> FALSE, down |-> FALSE, crashed |-> FALSE, procs |-> 0, written |-> <<>>, stops |-> <<>>,
            fate |-> [p \in (1 .. Prompts) \cup ServerPrompts |-> "unsent"], fx |-> <<>>, resumed |-> "", asked |-> FALSE, signin |-> FALSE,
            setting |-> Default, told |-> Default, account |-> "", drv |-> "", retiring |-> FALSE,
            unconf |-> FALSE, dir |-> "", here |-> TRUE, ddir |-> "", sdir |-> "", owner |-> "", summary |-> FALSE,
            lim |-> FALSE, dlim |-> FALSE, absent |-> FALSE, rm |-> 0, removing |-> FALSE, known |-> TRUE, refusing |-> FALSE,
            mark |-> FALSE, errored |-> FALSE, owe |-> FALSE, owework |-> FALSE, rec |-> 0, rcs |-> 0,
            agents |-> FALSE, busy |-> FALSE, astop |-> 0, cont |-> 0, pend |-> FALSE, exh |-> {},
            lerr |-> FALSE, thr |-> FALSE, lc |-> 0, lims |-> [p \in (1 .. Prompts) \cup ServerPrompts |-> 0],
            stale |-> FALSE, ad |-> 0, sr |-> FALSE, reports |-> TRUE, hold |-> FALSE, hidden |-> FALSE,
            sh |-> FALSE, adm |-> FALSE, rl |-> FALSE, rq |-> FALSE, re |-> FALSE, rf |-> FALSE,
            rs |-> FALSE, rp |-> FALSE, ch |-> FALSE]

----------------------------------------------------------------------------
\* The parts of a step, each from one supervisor record to the next.

\* These three output sequences are observations for the safety properties and code traces. No Next guard,
\* operational update or fairness guard reads them. The fair Timeout, StopWorking and ExitKilled actions also
\* change phase or escalation stage, so none becomes a stuttering step when Settles omits output history.
RecordOutput(history, event) == Append(history, event)
Fx(x, e) == [x EXCEPT !.fx = RecordOutput(@, e)]

\* The fields the driver's reports set (a continuation, the agents and busy marks, a stop of the last turn, a limit's
\* error) are cleared only in the instances that take the reports: elsewhere they never leave their cleared values.
\* TLC copies the whole record for each EXCEPT clause, on every edge the liveness check reads, and the clauses
\* alone made MCSupervisorAI and MCSupervisorAIUnknown half as fast again (and more) with not one state more.
ClearCont(x) == IF LimitReports THEN [x EXCEPT !.cont = 0, !.pend = FALSE, !.exh = {}] ELSE x
ClearLerr(x) == IF LimitReports THEN [x EXCEPT !.lerr = FALSE] ELSE x
\* A rate limit's mark (thr) is set only where recoveries are (ThrottleErred), and cleared only there.
ClearThr(x) == IF MaxRecoveries > 0 THEN [x EXCEPT !.thr = FALSE] ELSE x
ClearAgents(x) == IF AgentReports THEN [x EXCEPT !.agents = FALSE, !.busy = FALSE] ELSE x
ClearAstop(x) == IF AgentReports THEN [x EXCEPT !.astop = 0] ELSE x

\* The text gathered for the open turn goes into the tab as the AI's entry.
Flush(x) == IF x.gathered THEN [Fx(x, E("F", x.open, 0)) EXCEPT !.gathered = FALSE] ELSE x

\* The open turn ends without its done: a notice that it was cut short. The prompt is never written again.
CutOpen(x) == ClearCont([Fx(x, E("X", x.open, 0)) EXCEPT !.fate[x.prompt] = "cut", !.open = 0, !.prompt = 0])

\* Whether a session that breaks recovers by itself: TRUE; the witness WSupBrokenStays replaces it with FALSE.
Recovering == TRUE

\* Whether a recovery owed shows busy while its failure shows (a driver failed, a turn's error): FALSE, a broken
\* session shows down until its recovery's work or the person's runs (Glenn, 2026-11-29: "if the session is broken,
\* just make the cursor red. the end."), and a recovery still owed once the break is mended (a sign-in, a hello, an
\* admin start) shows busy; the witness WSupOwedBusy replaces it with TRUE, as the code did from 2026-11-30 (#231) to
\* 2026-12-04.
OwedShowsBusy == FALSE

\* Whether the server's prompt shows as the person's entry: FALSE, a system prompt shows nothing (Glenn, 2026-11-30);
\* the witness WSupResumeAsPerson replaces it with TRUE, as the code did before.
ShowsSystemPrompt == FALSE

\* Whether a turn's rate limit or overload is owed a recovery: FALSE, nexus retries nothing on top of the harness;
\* the witness WSupThrottleRecovers replaces it with TRUE, as the code did before.
OwesThrottle == FALSE
\* The server's prompt r first among the waiting prompts, shown only where ShowsSystemPrompt (never, but the witness).
PutFirst(x, r) ==
    LET y == IF ShowsSystemPrompt THEN Fx(x, E("P", 0, r)) ELSE x IN
    [y EXCEPT !.waiting = <<r>> \o @, !.fate[r] = "waiting"]

\* The open turn's own error: kept to Close, where it owes a recovery, and shown down until the next turn opens
\* (Supervisor::activity). An instance with no recoveries (MaxRecoveries = 0) leaves it out: there it owes nothing,
\* and the bit alone, kept from the error to the next turn, would nearly double that instance's states for the
\* colour (MCSupervisor.cfg: 88,224 distinct states without it, 163,268 with). The recovery instances
\* (MCSupervisorRecoverOne, Two), the witness WSupBrokenStays and the trace check (SupervisorTrace) keep it.
TurnErred(x) == IF MaxRecoveries > 0 THEN ClearThr(ClearLerr([x EXCEPT !.errored = TRUE])) ELSE x
\* The open turn's rate limit or overload (the driver's code rate-limit), after the harness's own retries: shown down as
\* an error is, and owing no recovery at Close unless OwesThrottle (the owner, 2026-11-30: "without attempting to
\* circumvent any limits or try to put any additional load onto anthropic's services"). The last error of the turn
\* decides, as in the code (Supervisor::receive, turnErrorRecovers_).
ThrottleErred(x) == IF MaxRecoveries > 0 THEN ClearLerr([x EXCEPT !.errored = TRUE, !.thr = TRUE]) ELSE x
\* The open turn's usage or model limit: shown down as an error is, but no broken session: it owes no recovery at Close
\* (Supervisor::receive, turnErrorRecovers_).
LimitErred(x) == IF MaxRecoveries > 0 THEN [x EXCEPT !.errored = TRUE, !.lerr = TRUE, !.thr = FALSE] ELSE x

\* A recovery owed for work is durable work (Supervisor::markWorking): the recovery itself is in memory only, so a
\* server that stops or crashes before its backoff runs it keeps the mark, and the next server tells the AI to go on
\* (found by the agents soak, tests/link/agents_soak.cpp). KeepsOwedWork is TRUE; the witness WSupOwedWorkLost
\* replaces it with FALSE, as the code before 2026-11-30, whose mark was the open turn alone.
KeepsOwedWork == TRUE
OwedWork(x) == KeepsOwedWork /\ x.owe /\ x.owework

\* A failure that leaves the session broken owes a recovery (w: the AI was working), unless the server is stopping or
\* the window's recoveries are spent (Supervisor::owe).
Owe(x, w) ==
    IF Recovering /\ ~x.down /\ x.rec < MaxRecoveries /\ x.rcs < MaxRecovered
    THEN [x EXCEPT !.owe = TRUE, !.owework = @ \/ w]
    ELSE x

\* The driver is gone or going: the text gathered, a notice of why, and the open turn cut. It failed (crashed): the
\* AI shows down until a driver says hello again (Activity), or a recovery is owed for it.
Abandon(x) ==
    LET y == Owe([Fx(Flush(x), E("N", 0, 0)) EXCEPT !.crashed = TRUE, !.refusing = FALSE], x.phase = "working") IN
    IF y.open # 0 THEN CutOpen(y) ELSE y

\* End the driver with no turn open: close its input; TERM and KILL follow on deadlines.
QuietEnd(x) == [x EXCEPT !.phase = "ending", !.stage = "closed", !.refusing = FALSE]

\* End the driver: abandon it and close its input.
End(x) == QuietEnd(Abandon(x))

\* The open turn's done. A driver that said it has no credential exits next: it is ended, never given a prompt. A turn
\* with an error of its own owes a recovery: told to go on if it was working, not if it was stopped.
Close(x) ==
    LET y == ClearCont([x EXCEPT !.fate[x.prompt] = "answered", !.open = 0, !.prompt = 0, !.phase = "idle",
                                 !.finished = TRUE, !.failed = 0])
        z == IF x.errored /\ ~x.lerr /\ (~x.thr \/ OwesThrottle) THEN Owe(y, x.phase = "working") ELSE y
    IN IF x.nocred THEN QuietEnd(z) ELSE z

\* Write the oldest waiting prompt to an idle driver as the next turn. V(x) is what the driver runs it with: what it
\* was told, with each non-empty field of the settings line written first (none when nothing differs).
\* A continuation (cont) goes first, and leaves nothing waiting: it is the turn a limit interrupted, written again.
\* Nothing is written while the credits' hold stands (ch: Supervisor::writeNext), to a driver the person's restart started
\* past it.
WriteNextWith(V(_), x) ==
    IF x.phase = "idle" /\ (x.cont # 0 \/ x.waiting # <<>>) /\ ~x.ch
    THEN LET c == x.cont # 0
             p == IF c THEN x.cont ELSE Head(x.waiting) IN
         ClearThr(ClearLerr([x EXCEPT !.open = x.next, !.prompt = p, !.next = x.next + 1, !.waiting = IF c THEN @ ELSE Tail(@),
                   !.written = RecordOutput(@, [p |-> p, t |-> x.next, v |-> V(x), sum |-> x.summary \/ c]), !.fate[p] = "open",
                   !.phase = "working", !.told = V(x), !.summary = FALSE, !.errored = FALSE, !.owe = FALSE,
                   !.owework = FALSE]))
    ELSE x
Told(x) == [m |-> IF x.setting.m # "" THEN x.setting.m ELSE x.told.m,
            e |-> IF x.setting.e # "" THEN x.setting.e ELSE x.told.e]
WriteNext(x) == WriteNextWith(Told, x)

\* Start a driver when a prompt waits, or the person's restart owes one (rl: PersonRestart), and none is alive and the
\* instance is here, in the session's directory, under
\* the session's account, with --resume the last ID reported by that account in that directory. An incompatible ID
\* is dropped (D), and when the conversation has turns the first send owes a summary, said in a notice. With no driver
\* configured the start names no program, and so nothing to resume: it fails, as the exit that follows says.
Drop(x) ==
    IF x.session # "" /\ (x.sdir # x.dir \/ x.owner # x.account)
    THEN [(IF x.next > 1 THEN Fx(x, E("N", 0, 0)) ELSE x) EXCEPT !.session = "", !.sdir = "", !.owner = "",
                                                                 !.summary = @ \/ x.next > 1]
    ELSE x
\* Whether a start gives the driver the person's restart owes (PersonRestart): TRUE; the witness WSupRestartNeverStarts
\* replaces it with FALSE.
RelaunchStarts == TRUE
\* Held by the credits' hold alone (ch, with no hold for a sign-in, sh, nor a missing login, nocred): only then is the
\* start the person's restart owes given past the hold (Supervisor::creditsHeldOnly). A sign-in's hold always wins
\* (AdminNeverPastSignIn; review of d61e2697: the code gave it past both). The witness WSupRestartPastSignIn replaces it
\* with one that reads the credits' hold alone, as the code before did.
PastCredits(x) == x.ch /\ ~x.sh /\ ~x.nocred
StartDriverWith(D(_), x) ==
    IF x.phase = "none" /\ (x.waiting # <<>> \/ x.cont # 0 \/ (x.rl /\ RelaunchStarts)) /\
       (~x.blocked \/ (x.rl /\ PastCredits(x))) /\ ~x.down /\ x.here /\
       ~x.absent
    THEN LET y == D(x) IN
         ClearAgents([y EXCEPT !.phase = "starting", !.procs = @ + 1, !.finished = FALSE, !.nocred = FALSE,
                   !.resumed = IF y.unconf THEN "" ELSE y.session, !.drv = y.account,
                   !.told = IF y.unconf THEN Default ELSE y.setting,
                   !.retiring = FALSE, !.ddir = y.dir, !.dlim = y.lim, !.stale = FALSE, !.hidden = FALSE,
                   !.rl = FALSE, !.re = FALSE, !.rs = y.rl])
    ELSE x
StartDriver(x) == StartDriverWith(Drop, x)

\* With no turn open, a driver started under an account that is no longer the session's, or in a directory that is no
\* longer the session's, or any while the instance is elsewhere, or one told a field the session has put back to the
\* default, is ended quietly: the next one starts on the defaults under the session's account, in its directory. So is
\* any while the AI is out of ais.json.
Cleared(x) == (x.told.m # "" /\ x.setting.m = "") \/ (x.told.e # "" /\ x.setting.e = "")
Moved(x) == x.ddir # x.dir \/ ~x.here
\* A driver started under another limit than the session's (Supervisor::retire's driverLimited_ check).
OtherLimit(x) == x.dlim # x.lim
\* So is one whose turn the person's restart stopped (re), once that turn has ended (PersonRestart).
RetireAll(C(_), L(_), x) ==
    IF x.phase = "idle" /\ (x.drv # x.account \/ C(x) \/ Moved(x) \/ L(x) \/ x.absent \/ x.re)
    THEN [QuietEnd(x) EXCEPT !.retiring = TRUE, !.re = FALSE] ELSE x
RetireWith(C(_), x) == RetireAll(C, OtherLimit, x)
Retire(x) == RetireWith(Cleared, x)

\* When a driver is configured, the AI is in ais.json, no turn is open, no prompt waits and starting is not
\* held back: the oldest queued prompt joins the waiting prompts, shown as the person's entry. One per turn: it waits,
\* or is written as the turn that opens.
Take(x) ==
    IF ~x.unconf /\ x.here /\ ~x.absent /\ x.open = 0 /\ x.waiting = <<>> /\ ~x.blocked /\ ~x.down /\ x.queue # <<>>
    THEN LET p == Head(x.queue) IN
         [Fx(x, E("P", 0, p)) EXCEPT !.queue = Tail(@), !.waiting = <<p>>, !.fate[p] = "waiting"]
    ELSE x

\* What follows every step. The witnesses break a part through AdvanceAll.
\* A continuation held: for the person's choice after a model limit (pend), for an account that has not hit its
\* limit on it (Awaiting), or for a driver configured. Held, nothing follows the step (Supervisor::advance); with a
\* continuation owed, nothing queued is taken: it is the next send.
Awaiting(x) == x.cont # 0 /\ x.open = 0 /\ ~x.pend /\ x.account \in x.exh
Held(x) == x.pend \/ Awaiting(x) \/ (x.cont # 0 /\ x.unconf)
\* Where a driver may start for the person's restart (PersonRestart): the server running, the instance here, the AI in
\* ais.json, a driver configured.
CanStart(x) == ~x.down /\ x.here /\ ~x.absent /\ ~x.unconf
\* A start the person's restart owes (rl) with no driver alive that cannot be given (the AI taken out of ais.json, its
\* place moved, its driver taken out of the drivers file, the server stopping, or starting held: the driver it ended
\* said it has no login) is dropped, said in the session as a failed start (a notice), and never waits on: it would
\* hold every swap (review of 06cebecc). rf marks it.
DropOwed(x) ==
    IF x.rl /\ x.phase = "none" /\ ((x.blocked /\ ~PastCredits(x)) \/ ~CanStart(x))
    THEN [Fx(x, E("N", 0, 0)) EXCEPT !.rl = FALSE, !.rf = TRUE]
    ELSE x
\* Held, the start the person's restart owes (rl) is still given: it opens no turn, and what is held stays held.
AdvanceAll(Tk(_), Rt(_), Wn(_), x0) ==
    LET x == DropOwed(x0) IN
    IF Held(x) THEN (IF x.rl THEN StartDriver(x) ELSE x) ELSE Wn(StartDriver(Rt(IF x.cont = 0 THEN Tk(x) ELSE x)))
AdvanceWith(Tk(_), x) == AdvanceAll(Tk, Retire, WriteNext, x)
Advance(x) == AdvanceWith(Take, x)

\* Every step starts with no effects, and is not a stop, a sign-in or a removal until it says so.
Fresh == ClearAstop([s EXCEPT !.fx = <<>>, !.asked = FALSE, !.signin = FALSE, !.removing = FALSE, !.sr = FALSE,
                                !.adm = FALSE, !.rq = FALSE, !.rf = FALSE, !.rp = FALSE])

\* The driver is gone: a failed start is one that finished no turn (and was not ended for an account change).
\* A driver that exits while the person's restart stops its turn (re) is ended for the restart, as RestartCut ends one
\* that misses the stop's deadline: the text kept, the turn cut, no crash shown and no recovery owed (review of
\* 194646b1). The witness WSupRestartExitCrash abandons it, as the code before did. RestartCut is defined below, so
\* this takes it as Ab's alternative.
ExitedVia(Ab(_), x) ==
    LET y == IF x.phase = "ending" THEN x ELSE Ab(x)
        count == ~y.finished /\ ~y.blocked /\ ~y.down /\ ~y.retiring /\ ~y.rl
        f == IF count THEN y.failed + 1 ELSE y.failed
        z == ClearAgents([y EXCEPT !.phase = "none", !.stage = "none", !.procs = @ - 1, !.failed = f, !.finished = FALSE,
                       !.nocred = FALSE, !.gathered = FALSE, !.drv = "", !.told = Default, !.retiring = FALSE,
                       !.ddir = "", !.dlim = FALSE, !.refusing = FALSE, !.stale = FALSE, !.hidden = FALSE, !.re = FALSE,
                       !.rs = FALSE])
    IN IF count /\ f >= MaxFailedStarts THEN [Fx(z, E("N", 0, 0)) EXCEPT !.blocked = TRUE] ELSE z
RestartExitCut(x) == [CutOpen(Flush(x)) EXCEPT !.re = FALSE]
RestartOrAbandon(x) == IF x.phase = "stopping" /\ x.re THEN RestartExitCut(x) ELSE Abandon(x)
ExitedWith(x) == ExitedVia(RestartOrAbandon, x)

\* An error of code no-credential (v): the driver ends the open turn, if any, and exits (protocol rule 11). No
\* driver is started until the person's next prompt, and this one is ended once no turn is open. The hold is for a
\* sign-in (sh), which only the person gives (AdminStart never lifts it).
\* A provider the harness could not reach (code unreachable: "Authentication required" with a network cause, the
\* drivers' reach.py) is no lost login: it is an error of code "" here, one more harness failure owed its recovery,
\* never nocred; the walk (tests/server/supervisor_walk.cpp) emits it so, and the trace check holds the code to that.
NoCredential(m, x) ==
    IF m.v # "no-credential" THEN x
    ELSE LET y == [x EXCEPT !.blocked = TRUE, !.nocred = TRUE, !.sh = TRUE, !.ch = FALSE] IN
         IF y.phase = "idle" THEN QuietEnd(y) ELSE y

\* A usage or model limit (m.v), for the open turn or for none (m.t = 0: the open turn's all the same). It is shown
\* as the turn's error (or a notice), and owes no recovery. It hands the work on (a checkpoint) when the turn works
\* on an account and another is selected since (a usage limit), or on any account (a model limit): the text so far is
\* kept, the prompt becomes the continuation (cont; lims counts the limits that made it one), the account it ran on
\* has hit its limit on it (exh), a model limit on the same account waits for the person's choice (pend), and the
\* driver is ended quietly; a turn that erred before it ends in the limit (lerr), so owes no recovery and shows red
\* as a limit's does (Supervisor::message: the cut turn gets no done). An error of a turn not open is dropped. lc
\* bounds the instance (MaxLimitReports).
Limited(x, m) ==
    LET cur == m.t = 0 \/ (m.t = x.open /\ x.open # 0)
        model == m.v = "model"
        repl == x.account # "" /\ x.account # x.drv
        ck == cur /\ x.phase = "working" /\ x.drv # "" /\ x.account # "" /\ (model \/ repl)
        y0 == [x EXCEPT !.lc = @ + 1]
        y1 == IF ck THEN Flush(y0) ELSE y0
        y2 == IF m.t = 0 THEN Fx(y1, E("N", 0, 0))
              ELSE IF m.t = x.open /\ x.open # 0 THEN LimitErred(Fx(y1, E("E", m.t, 0)))
              ELSE y1
    IN IF ck
       THEN [QuietEnd(y2) EXCEPT !.cont = x.prompt, !.exh = @ \cup {x.drv}, !.pend = model /\ ~repl,
                                 !.open = 0, !.prompt = 0, !.fate[x.prompt] = "waiting", !.retiring = TRUE,
                                 !.lims[x.prompt] = @ + 1, !.lerr = @ \/ y2.errored]
       ELSE y2

\* The done of a turn the person's restart stopped (re; the blank slate's, Supervisor::blankStep's blankTurn_): child
\* agents or the harness's own work it still reports outlive it, and are stopped as a stop with no turn open stops them
\* (astop), before the driver is ended for the restart.
LeftoverStop(x, y) ==
    IF x.re /\ x.open # 0 /\ y.phase = "idle" /\ y.open = 0 /\ (y.agents \/ y.busy) THEN [y EXCEPT !.astop = x.open] ELSE y

\* A message from the driver.
ReceiveWith(x, m, Txt(_, _)) ==
    CASE x.phase = "ending"   -> x
      [] x.phase = "starting" -> IF ~x.refusing /\ m.kind = "hello" /\ (m.v = "1" \/ (m.v = "1n" /\ ~x.dlim))
                                 THEN [x EXCEPT !.phase = "idle", !.crashed = FALSE]
                                 \* Limited, and its hello lacks "limit": the refusal waits for the next line,
                                 \* whose error (a launcher that could not start the driver) is the cause told;
                                 \* any line, the exit or the deadline ends it (Supervisor::limitRefusal_).
                                 ELSE IF ~x.refusing /\ m.kind = "hello" /\ m.v = "1n"
                                 THEN [x EXCEPT !.refusing = TRUE]
                                 ELSE End(x)
      [] m.kind = "hello"      -> End(x)
      [] m.kind = "credential" -> IF m.v = "subscription" THEN x
                                  ELSE [End(x) EXCEPT !.blocked = TRUE, !.sh = @ \/ m.v = "none", !.ch = FALSE]
      [] m.kind = "session"    -> [x EXCEPT !.session = m.v, !.sdir = x.ddir, !.owner = x.drv]
      [] m.kind = "error"      -> NoCredential(m, IF m.t = 0 THEN Fx(x, E("N", 0, 0))
                                                 ELSE IF m.t = x.open THEN (IF m.v = "rate-limit" THEN ThrottleErred(Fx(x, E("E", m.t, 0)))
                                                                        ELSE TurnErred(Fx(x, E("E", m.t, 0))))
                                                 ELSE x)
      [] m.kind = "agents"     -> [x EXCEPT !.agents = (m.v = "1")]
      [] m.kind = "busy"       -> [x EXCEPT !.busy = (m.v = "1")]
      [] m.kind = "limit"      -> Limited(x, m)
      \* A compaction (Compaction.tla): an ok end appends its one entry after the text gathered so far, for whatever
      \* turn is open (none between turns); a start and a failed end append nothing.
      [] m.kind = "compaction" -> IF m.v = "ok" THEN Fx(Flush(x), E("C", x.open, 0)) ELSE x
      [] m.kind = "text"       -> Txt(x, m)
      [] m.t # x.open          -> End(x)
      [] m.kind = "text-end"   -> Flush(x)
      [] m.kind = "tool"       -> Fx(Flush(x), E("T", x.open, 0))
      [] m.kind = "done"       -> LeftoverStop(x, Close(IF m.v = "stopped" THEN Fx(Flush(x), E("K", x.open, 0)) ELSE Flush(x)))
      [] OTHER                 -> x

\* text gathers for the open turn; for any other turn it breaks the protocol.
Gather(x, m) == IF m.t = x.open /\ x.open # 0 THEN [x EXCEPT !.gathered = TRUE] ELSE End(x)

\* Whether an instance takes changes of the session's limit (SetLimit), as SignIns does for sign-ins: the instances
\* that spend their changes on something else replace it with MCSupervisor's NoLimitChanges. With it, a driver may
\* also say hello without the "limit" feature ("1n"), and one started limited that does is ended.
LimitChanges == TRUE

\* The messages a driver may write here: every kind, for turns about the open one.
Turns(x) == {t \in {x.open - 1, x.open, x.open + 1, x.next - 1, x.next} : t >= 1}
Messages(x) ==
    {[kind |-> "hello", t |-> 0, v |-> v] : v \in {"1", "2"} \cup (IF LimitChanges THEN {"1n"} ELSE {})} \cup
    {[kind |-> "credential", t |-> 0, v |-> b] : b \in Billings} \cup
    {[kind |-> "session", t |-> 0, v |-> i] : i \in Sessions} \cup
    {[kind |-> k, t |-> t, v |-> ""] : k \in {"text", "text-end", "tool"}, t \in Turns(x)} \cup
    {[kind |-> "done", t |-> t, v |-> o] : t \in Turns(x), o \in Outcomes} \cup
    {[kind |-> "error", t |-> t, v |-> c] : t \in Turns(x) \cup {0}, c \in {"", "no-credential"}} \cup
    \* A rate limit differs from another error only where a recovery can be owed.
    {[kind |-> "error", t |-> t, v |-> "rate-limit"] : t \in IF MaxRecoveries > 0 THEN Turns(x) ELSE {}} \cup
    (IF AgentReports THEN {[kind |-> k, t |-> 0, v |-> b] : k \in {"agents", "busy"}, b \in {"0", "1"}} ELSE {}) \cup
    (IF CompactionReports THEN {[kind |-> "compaction", t |-> 0, v |-> v] : v \in {"start", "ok", "failed"}} ELSE {}) \cup
    (IF LimitReports /\ x.lc < MaxLimitReports
     THEN {[kind |-> "limit", t |-> t, v |-> c] : t \in Turns(x) \cup {0}, c \in {"usage", "model"}} ELSE {})

----------------------------------------------------------------------------
\* The steps. Each witness passes a broken part through the With forms.

Keep == UNCHANGED <<sent, restarts, switches>>

\* The person sends prompt p: it shows, waits, and goes out when it can, however many wait (never refused for that;
\* MaxWaiting only bounds the instance).
\* A prompt also lifts the hold that failed starts put on starting drivers. With no driver configured the server
\* refuses it before it reaches the supervisor (Drivers::send): no step here; so it does while the AI is out of
\* ais.json.
PromptWith(Adv(_)) ==
    /\ ~s.down
    /\ ~s.unconf
    /\ ~s.absent
    /\ sent < Prompts
    /\ Len(s.waiting) < MaxWaiting
    /\ sent' = sent + 1
    /\ UNCHANGED <<restarts, switches>>
    /\ LET p == sent + 1
           x == Fresh
       IN s' = Adv([Fx(x, E("P", 0, p)) EXCEPT !.waiting = Append(@, p), !.fate[p] = "waiting",
                                                !.blocked = FALSE, !.sh = FALSE, !.ch = FALSE,
                                                !.failed = IF x.blocked THEN 0 ELSE @])
Prompt == PromptWith(Advance)

\* The person queues prompt p for later, however many are queued (the hub refuses none for that; MaxWaiting only
\* bounds the instance). Like a prompt, it lifts the hold on starting drivers.
QueuePromptWith(Adv(_)) ==
    /\ ~s.down
    /\ sent < Prompts
    /\ Len(s.queue) < MaxWaiting
    /\ sent' = sent + 1
    /\ UNCHANGED <<restarts, switches>>
    /\ LET p == sent + 1
           x == Fresh
       IN s' = Adv([x EXCEPT !.queue = Append(@, p), !.fate[p] = "queued", !.blocked = FALSE, !.sh = FALSE, !.ch = FALSE,
                             !.failed = IF x.blocked THEN 0 ELSE @])
QueuePrompt == QueuePromptWith(Advance)

\* The person stops the AI's work: a stop for the open turn, if one is open and no stop is out; while the driver
\* starts, the turn about to begin is cancelled (C). It never waits: it acts in the step it is given, or not at all.
\* The stop of the open turn, written once (Supervisor::stopOpen).
StopOpen(x) == [x EXCEPT !.phase = "stopping", !.stops = RecordOutput(@, x.open)]
DropCont(x) == [Fx(x, E("K", 0, 0)) EXCEPT !.cont = 0, !.pend = FALSE, !.exh = {}, !.fate[x.cont] = "cut"]
StopsAgents(x) == x.phase = "idle" /\ x.open = 0 /\ x.cont = 0 /\ (x.agents \/ x.busy) /\ x.next > 1
StopAgents(x) == [Fx(x, E("K", 0, 0)) EXCEPT !.astop = x.next - 1]
\* With no turn open, a continuation owed is dropped (its prompt is cut, never written again), and what follows every
\* step runs; with none, child agents or the harness's own work that outlived the last turn are stopped by a stop of
\* that turn, which ends them (Supervisor::stop; A).
\* Finding the turn stopping by the server's own stop (LimitSet), the stop takes back the prompt to go on that stop put
\* first: a turn the person stopped is never told to go on (TakeBack; Supervisor::stop).
TakesBack(x) == x.phase = "stopping" /\ x.open # 0 /\ x.waiting # <<>> /\ Head(x.waiting) \in LimitStops
TakeBack(x) == [x EXCEPT !.waiting = Tail(@), !.fate[Head(x.waiting)] = "cut"]
StopWithAll(Ok(_), C(_), A(_)) ==
    /\ Keep
    /\ s' = LET x == [Fresh EXCEPT !.asked = TRUE] IN
            CASE Ok(x)                                                  -> StopOpen(x)
              [] TakesBack(x)                                           -> TakeBack(x)
              [] ~Ok(x) /\ x.open = 0 /\ x.cont # 0                      -> Advance(DropCont(x))
              [] x.phase = "starting" /\ x.waiting # <<>> /\ x.cont = 0 -> C(x)
              [] StopsAgents(x)                                         -> A(x)
              [] OTHER                                                  -> x
StopWith(Ok(_), C(_)) == StopWithAll(Ok, C, StopAgents)

Working(x) == x.phase = "working"
\* The prompt the starting driver was to be given leaves the waiting prompts, stopped: it is never written.
CancelStart(x) == [Fx(x, E("K", 0, 0)) EXCEPT !.waiting = Tail(@), !.fate[Head(x.waiting)] = "cut"]
Stop == StopWith(Working, CancelStart)

\* Each step that ends with what follows every step takes that as A, so that the take's witnesses can break it
\* everywhere (NextTake); the plain forms pass Advance.
MessageA(m, Txt(_, _), A(_)) ==
    /\ s.procs > 0 /\ s.phase # "none"
    /\ Keep
    /\ s' = A(ReceiveWith(Fresh, m, Txt))
MessageWith(m, Txt(_, _)) == MessageA(m, Txt, Advance)
Message(m) == MessageWith(m, Gather)

\* A line the server refuses, or the driver's output or input closing: the driver is ended. The turn it cuts is a
\* turn's end: the next queued prompt may go.
BrokenA(A(_)) ==
    /\ s.procs > 0 /\ s.phase \notin {"none", "ending"}
    /\ Keep
    /\ s' = A(End(Fresh))
Broken == BrokenA(Advance)

\* The driver exits, by itself or by a signal.
ExitA(Ex(_), A(_)) ==
    /\ s.procs > 0 /\ s.phase # "none"
    /\ Keep
    /\ s' = A(Ex(Fresh))
ExitWith(Ex(_)) == ExitA(Ex, Advance)
Exit == ExitWith(ExitedWith)

\* A deadline passes: no hello, no done after a stop, or a grace period while ending.
TimeoutA(Starting(_), Stopping(_), A(_)) ==
    /\ \/ s.phase \in {"starting", "stopping"}
       \/ s.phase = "ending" /\ s.stage # "killed"
    /\ Keep
    /\ s' = LET x == Fresh IN
            A(CASE x.phase = "starting"                       -> Starting(x)
                      [] x.phase = "stopping"                       -> Stopping(x)
                      [] x.phase = "ending" /\ x.stage = "closed"   -> [x EXCEPT !.stage = "termed"]
                      [] OTHER                                      -> [x EXCEPT !.stage = "killed"])
TimeoutWith(Starting(_), Stopping(_)) == TimeoutA(Starting, Stopping, Advance)
\* A turn the person's restart stopped (re) whose done does not come by the stop's deadline: the driver is ended for
\* the restart, as at the turn's end, never as a failure: the text gathered kept, the turn cut, no crash shown, no
\* recovery owed, and the start the restart owes follows its exit (review of 06cebecc: it showed a crash notice).
RestartCut(x) == [QuietEnd(CutOpen(Flush(x))) EXCEPT !.retiring = TRUE, !.re = FALSE]
StopTimedOut(x) == IF x.re THEN RestartCut(x) ELSE End(x)
Timeout == TimeoutWith(End, StopTimedOut)

\* The server stops: every driver is ended, and none is started again. A driver with no turn open is ended quietly.
\* Whether the AI was working is kept (mark) for the next server, which tells it to go on.
Shutdown ==
    /\ ~s.down
    /\ Keep
    /\ s' = LET x == [Fresh EXCEPT !.down = TRUE, !.mark = ~s.re /\ ~s.rl /\ (s.open # 0 \/ OwedWork(s) \/ s.agents \/ s.busy),
                                   !.owe = FALSE,
                                   !.owework = FALSE] IN
            CASE x.phase \in {"none", "ending"} -> x
              [] x.open # 0                     -> End(x)
              [] OTHER                          -> QuietEnd(x)

\* The server starts again from what is durable. A turn left open is cut; waiting prompts go to a new driver. It reads
\* its committed AIs list: the AI is in it or out as before, but after a start that held none (known FALSE),
\* when the list may say either (v).
RestartA(R(_), A(_)) ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ UNCHANGED <<sent, switches>>
    /\ \E v \in BOOLEAN : s' = A(R([Fresh EXCEPT !.known = TRUE, !.absent = IF s.known THEN @ ELSE v]))
RestartWith(R(_)) == RestartA(R, Advance)
\* An AI working when the server stopped (the mark a Shutdown kept, or a turn a crash left open) is given the
\* server's prompt for this restart first, a system prompt that shows nothing, and the mark is cleared in the same step.
Interrupted(x) == x.mark \/ x.open # 0 \/ OwedWork(x) \/ x.agents \/ x.busy
\* The code's durable mark as it stands (DriverState::working, Supervisor::markWorking): while the server runs, the
\* work itself; once it stops, as it was at the stop.
MarkOf(x) == IF x.down THEN x.mark ELSE x.open # 0 \/ x.agents \/ x.busy \/ OwedWork(x)
\* Whether it was interrupted is read before the open turn is cut (the cut clears open).
\* A continuation still owed goes on by itself: it is the AI's next send already; and a server's prompt that waits
\* first already (a recovery's, written just before a crash) tells the AI to go on: one is enough
\* (Supervisor::Supervisor; OneResumeAtATime).
FirstIsServers(x) == x.waiting # <<>> /\ Head(x.waiting) \in ServerPrompts
Resumed(x, was, r) ==
    IF was /\ x.cont = 0 /\ ~FirstIsServers(x)
    THEN PutFirst(x, r)
    ELSE x
\* With no driver configured the server drops what waited, with a notice, before the session's supervisor starts
\* (Drivers::start: the driver does not resolve).
Unresolved(x) ==
    IF x.unconf /\ x.waiting # <<>>
    THEN [Fx(x, E("N", 0, 0)) EXCEPT !.waiting = <<>>,
                                     !.fate = [p \in DOMAIN @ |-> IF \E i \in 1 .. Len(x.waiting) : x.waiting[i] = p
                                                                  THEN "cut" ELSE @[p]]]
    ELSE x
Settled(x) == Unresolved(IF x.open # 0 THEN CutOpen(x) ELSE x)
\* Whether a restart from x tells the AI to go on.
Tells(x) == LET y == Settled(x) IN Interrupted(x) /\ y.cont = 0 /\ ~FirstIsServers(y)
Restarted(x) ==
    LET y == Resumed(Settled(x), Interrupted(x), ResumeOf(restarts + 1)) IN
    ClearThr(ClearLerr(ClearAgents([y EXCEPT !.mark = FALSE, !.phase = "none", !.stage = "none", !.gathered = FALSE,
              !.finished = FALSE, !.failed = 0, !.blocked = FALSE, !.sh = FALSE, !.ch = FALSE, !.nocred = FALSE, !.down = FALSE,
              !.procs = 0, !.drv = "",
              !.told = Default, !.retiring = FALSE, !.crashed = FALSE, !.ddir = "", !.dlim = FALSE, !.refusing = FALSE,
              !.errored = FALSE, !.owe = FALSE, !.owework = FALSE, !.rec = 0, !.stale = FALSE, !.hidden = FALSE,
              !.reports = TRUE, !.hold = FALSE, !.rl = FALSE, !.re = FALSE, !.rs = FALSE])))
Restart == RestartWith(Restarted)

\* The server starts again and its committed AIs list does not read (server.cpp restoreAll: Hub::keepWith), so it
\* holds none: the AI is not known to be in it, and reads out (Drivers::listed is false with no list) until one is
\* applied. Ab is what it reads as: TRUE, out; the witness passes FALSE. Only where the AI may be taken out at all
\* (MaxRemovals > 0), so that the other instances keep their state spaces.
RestartUnknownWith(Ab) ==
    /\ MaxRemovals > 0
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ UNCHANGED <<sent, switches>>
    /\ s' = Advance(Restarted([Fresh EXCEPT !.known = FALSE, !.absent = Ab]))
RestartUnknown == RestartUnknownWith(TRUE)

\* The first AIs list applied after a start that held none (Hub::applyAccounts from no registry): the AI is in
\* it (v) or not, from that list alone, and the supervisor is told so (Drivers::present); what waits goes on if it is in.
Learn(v) ==
    /\ ~s.known
    /\ Keep
    /\ s' = Advance([Fresh EXCEPT !.known = TRUE, !.absent = ~v])

\* The person sets the session's model and effort (v): the next send is written with it, and an idle driver told a
\* field v clears is ended (Retire; with a turn open, the Advance at its end does it). Nothing else happens.
SetSettingWith(St(_, _), v) ==
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = St(Fresh, v)
SettingSet(x, v) == Retire([x EXCEPT !.setting = v])
SetSetting(v) == SetSettingWith(SettingSet, v)

\* The person sets the session's account (a). A driver started under another is ended once no turn is open (Advance).
SetAccountWith(Ac(_, _), a) ==
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Ac(Fresh, a)
\* A switch to another account tells the AI to go on (Glenn, 2026-12-04: "I would like you to push an implicit [Please
\* continue] after I switch to a new account"; Supervisor::accountSwitched, called by Drivers when the hub committed the
\* person's switch): the server's prompt for this change first among the waiting prompts, a system prompt that shows
\* nothing, in the same step, so the next driver, started under the new account, is sent it as its first turn. Only
\* with no turn open (a turn that runs finishes on the old account, and a usage limit hands its work on by itself:
\* never into an open turn), no continuation owed (it is the AI's next send already), nothing waiting (a prompt of the
\* person's, or the server's own prompt to go on, is enough), the server not stopping and the AI in ais.json (the hub
\* refuses a switch for an AI out of it). A switch the hub refuses never reaches the supervisor: nothing is written.
\* SwitchTold is TRUE; the witness WSupSwitchUntold replaces it with FALSE, the code before 2026-12-04. SwitchWhen is
\* SwitchTells; the witness WSupSwitchIntoTurn replaces it with any change of account, open turn or not.
SwitchTells(x, a) == a # x.account /\ x.open = 0 /\ x.cont = 0 /\ x.waiting = <<>> /\ ~x.down /\ ~x.absent
SwitchTold == TRUE
SwitchWhen(x, a) == SwitchTells(x, a)
Switched(x, a) ==
    LET y == [x EXCEPT !.account = a] IN
    IF SwitchTold /\ SwitchWhen(x, a) THEN PutFirst(y, SwitchOf(switches + 1)) ELSE y
AccountSet(x, a) == Advance(Switched(x, a))
SetAccount(a) == SetAccountWith(AccountSet, a)

\* The session's instance changed (an edit): its directory is d, and h says whether it is on this machine. A driver
\* started elsewhere is ended once no turn is open (Advance), and the next starts in d (Drop decides whether it
\* resumes).
SetPlaceWith(Pl(_, _, _), d, h) ==
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Pl(Fresh, d, h)
PlaceSet(x, d, h) == Advance([x EXCEPT !.dir = d, !.here = h])
SetPlace(d, h) == SetPlaceWith(PlaceSet, d, h)

\* The drivers file loses the AI's driver (c), or gives it back: the next start runs what it names, and with
\* one again, what waits for it goes on (Supervisor::configure). It counts as a change of the person's.
Reconfigure(c) ==
    /\ switches < MaxSwitches
    /\ c # s.unconf
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Advance([Fresh EXCEPT !.unconf = c])

\* The session's account signed in while starting is held back: its login arrived through the secret dialog
\* (docs/secrets.md, Drivers::signedIn). Like a prompt, it lifts the hold, without a restart, so what waits goes on
\* and the oldest queued prompt is taken. It counts as a change of the person's (they pasted the login).
\* SignIns says whether an instance takes it: TRUE here; the per-commit switch and place instances replace it with
\* MCSupervisor's NoSignIns, so that their one change stays a setting, an account or a place, and
\* MCSupervisorSignIn.cfg spends its one change on a sign-in instead.
SignIns == TRUE
SignIn ==
    /\ SignIns
    /\ s.blocked
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Advance([Fresh EXCEPT !.blocked = FALSE, !.sh = FALSE, !.ch = FALSE, !.failed = 0, !.signin = TRUE])

\* What the AI is doing, as the window's state cursor shows it (Supervisor::activity; sync/sessions.h Activity):
\* "down" while starting is held back; else "busy" while a turn is open or about to begin (a prompt waits with the
\* instance here and the AI in ais.json, or a driver starts); else "down" when no driver is configured, or the
\* instance is on another machine, or the AI is out of ais.json, or when the last driver failed and none has
\* said hello since, unless the server is stopping; else "idle". The trace
\* binds the code's to this one at every step (SupervisorTrace.tla).
\* Child agents show working; the harness's own work, or a continuation owed and not waiting for the person, busy; a
\* model limit waiting for the person's choice, down.
ActivityOf(x) ==
    IF x.blocked THEN "down"
    ELSE IF x.agents THEN "working"
    ELSE IF x.open # 0 \/ x.busy \/ ((x.waiting # <<>> \/ x.cont # 0) /\ ~x.pend /\ x.here /\ ~x.absent) \/
            x.phase = "starting" \/
            (x.owe /\ (OwedShowsBusy \/ ~(x.crashed \/ x.errored)) /\ x.here /\ ~x.absent /\ ~x.unconf) THEN "busy"
    ELSE IF x.pend THEN "down"
    ELSE IF x.unconf \/ ~x.here \/ x.absent \/ (x.crashed /\ ~x.down) \/ x.errored THEN "down"
    ELSE "idle"

\* An AI with fleet admin asks nexus to start this AI's driver again (nexus_bus_status start; Drivers::adminStart,
\* Supervisor::adminStart; rough edge re-8ef092a8, 2026-12-04: an AI shown "driver down" that no AI could mend). Only
\* while the AI shows down, with a driver configured, its place here, the AI in ais.json, the server running and no
\* model limit waiting for the person; and never while starting is held for a sign-in (sh), which only the person
\* gives: that answer starts nothing and asks for no login. The hold lifts as a sign-in lifts it, and the failure shown
\* is cleared as a recovery clears it (crashed, errored); what follows every step goes on, so what waits gets a driver,
\* and a recovery owed runs at its time. It counts as a change (switches). AdminStarts says whether an instance takes
\* it: FALSE here, so that the instances before it keep their state spaces; MCSupervisorAdminStart.cfg and the code's
\* trace (SupervisorTrace.cfg) turn it on. AdminMends is the guard on the hold; the witness WSupAdminPastSignIn puts
\* in one that passes a hold for a sign-in.
AdminStarts == FALSE
AdminMends(x) == ~x.sh
AdminStartWith(Ok(_)) ==
    /\ AdminStarts
    /\ ActivityOf(s) = "down"
    /\ Ok(s)
    /\ ~s.nocred /\ ~s.down /\ s.here /\ ~s.absent /\ ~s.unconf /\ ~s.pend
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Advance(ClearThr(ClearLerr([Fresh EXCEPT !.blocked = FALSE, !.sh = FALSE, !.ch = FALSE, !.failed = 0, !.crashed = FALSE,
                                                     !.errored = FALSE, !.adm = TRUE])))
AdminStart == AdminStartWith(AdminMends)

\* The person's restart of the AI's driver (/restart typed in its tab, or `nexus-server restart-ai <ai>`;
\* Supervisor::restart, Drivers::restartAI): the person's stop, then a new launch that reads the files as they are now
\* (the drivers file, the launcher's profile and the grants in its config.json), resuming the same harness session as
\* any start does. The owner, 2026-12-11: "Restart should restart. It takes priority." / "Just. Restart." / "both should
\* clear everything" / "It's fair to say you should probably implicitly /stop before you restart." / "These are
\* intentionally destructive commands. They mean what they say.": it is taken in every state, never refused, never
\* asked about, and it runs the stop's own blank slate first (BlankStop, the code's blankStep): what waits and what is
\* queued are dropped and the work stopped. Then: an open turn's driver is ended once that turn has ended (re, by
\* Retire); a driver starting, or idle (its child agents or its harness's own work with it), is ended quietly at once;
\* one ending goes on ending. Where a driver may start (CanStart: the server running, the instance here, the AI in
\* ais.json, a driver configured), every hold on starting is lifted but a sign-in's for a restart the person did not
\* ask for (RelaunchedBy), the failure shown cleared, and a start is owed (rl, in memory only), which StartDriver gives
\* once no driver is alive, with nothing to send (it opens no turn), even past a model limit's or a continuation's hold
\* (Advance). A start that fails then fails as any start does. Where none may start, the step still ends what runs,
\* owes no start, and the code says the start failed and why (rf); one owed that can no longer be given when the old
\* driver has gone is dropped and said as a failed start (DropOwed). Out of credits the credits' hold is the code's
\* alone (OutOfCredits.tla RestartAIWith): it is kept, so nothing goes to the account before the reset. A turn whose
\* done does not come by the stop's deadline, or whose driver exits first, is ended for the restart, never as a crash
\* (RestartCut, RestartExitCut), and a server that stops mid-restart keeps no working mark for it (Shutdown), so the
\* next start sends no "Please continue" for it. It counts as a change (switches). PersonRestarts says whether an
\* instance takes it: FALSE here, so that the instances before it keep their state spaces; MCSupervisorRestartAI.cfg
\* and the code's trace (SupervisorTrace.cfg) turn it on. The witness WSupRestartKeepsQueue gives a restart that keeps
\* the queue, WSupRestartNeverStarts a StartDriver that ignores rl (RelaunchStarts FALSE), and WSupRestartExitCrash a
\* driver's exit during the restart's stop shown as a crash. rq is the ghost of a step that took it.
PersonRestarts == FALSE
EndsWhatRuns(x) ==
    CASE x.phase = "working"               -> [x EXCEPT !.phase = "stopping", !.stops = RecordOutput(@, x.open), !.re = TRUE]
      [] x.phase = "stopping"              -> [x EXCEPT !.re = TRUE]
      [] x.phase \in {"idle", "starting"}  -> [QuietEnd(x) EXCEPT !.retiring = TRUE]
      [] OTHER                             -> x
\* p: the person asked (/restart in the AI's tab), or not (`nexus-server restart-ai`, an admin AI's or a shell's). Only
\* the person's own restart lifts a hold for a sign-in (sh) and a missing credential with it: "nothing but the person
\* brings a sign-in card" (rough edge re-8ef092a8; AdminNeverPastSignIn). Another's keeps that hold, so the start it
\* owes is dropped as a failed start (DropOwed) unless the hold is gone by then. rp is the ghost of p. The credits'
\* hold (ch) is kept, and with it the hold and a turn's error (Supervisor::restart: nothing goes to the account before
\* its reset); the start owed is given past it alone (PastCredits), never past a sign-in's kept with it.
RelaunchedBy(p, x) ==
    LET keep == ~p /\ x.sh
        z == ClearThr([x EXCEPT !.rq = TRUE, !.rp = p, !.rl = TRUE, !.blocked = keep \/ x.ch, !.failed = 0,
                                !.crashed = FALSE, !.errored = x.ch /\ x.errored, !.sh = keep,
                                !.nocred = keep /\ x.nocred])
        y == IF CanStart(x)
             THEN IF x.ch THEN z ELSE ClearLerr(z)
             ELSE [x EXCEPT !.rq = TRUE, !.rp = p, !.rf = TRUE, !.rl = FALSE]   \* and a start owed before goes with it
    IN EndsWhatRuns(y)
Relaunched(x) == RelaunchedBy(TRUE, x)
\* The person's stop first, the blank slate's own step (Supervisor::blankStep; the owner, 2026-12-11: "implicitly /stop
\* before you restart", "both should clear everything"): every prompt waiting for the driver and every one queued is
\* dropped (cut; another AI's message among them, its sender told by the hub: StopGrey.tla DroppedTold), a continuation with no turn
\* open is dropped, a recovery owed tells nothing, and the work is stopped: an open turn gets a stop (and the
\* blank slate's "Stopped."), the last turn's child agents or harness work a stop with no turn open (astop). That the AI
\* is then stopped and nothing opens a turn of it is StopGrey.tla's (Restart). The witness WSupRestartKeepsQueue gives a
\* step that keeps the queue (PersonRestartVia).
Gone(x) == {x.waiting[i] : i \in 1 .. Len(x.waiting)} \cup {x.queue[i] : i \in 1 .. Len(x.queue)}
BlankStopWith(KeepQueue, x) ==
    LET g == IF KeepQueue THEN {x.waiting[i] : i \in 1 .. Len(x.waiting)} ELSE Gone(x)
        y0 == [x EXCEPT !.waiting = <<>>, !.queue = IF KeepQueue THEN @ ELSE <<>>, !.owework = FALSE,
                        !.fate = [p \in DOMAIN @ |-> IF p \in g THEN "cut" ELSE @[p]]]
        y1 == IF y0.open = 0 /\ y0.cont # 0
              THEN [y0 EXCEPT !.fate[y0.cont] = "cut", !.cont = 0, !.pend = FALSE, !.exh = {}]
              ELSE y0
    IN CASE y1.phase = "working" -> Fx(StopOpen(y1), E("K", 0, 0))
         [] StopsAgents(y1)      -> StopAgents(y1)
         [] OTHER                -> y1
BlankStop(x) == BlankStopWith(FALSE, x)
PersonRestartVia(B(_), R(_, _), p) ==
    /\ PersonRestarts
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Advance(R(p, B(Fresh)))
PersonRestartWith(R(_, _), p) == PersonRestartVia(BlankStop, R, p)
PersonRestartBy(p) == PersonRestartWith(RelaunchedBy, p)
PersonRestart == \E p \in BOOLEAN : PersonRestartBy(p)

\* The credits' hold (ch; Supervisor::rotationExhausted, Config::outAtStart): the account is out of credits with a
\* reset ahead, so starting is held and nothing goes to it before the reset; the person's prompt, a sign-in, an admin's
\* start or a server's restart lifts it, as each lifts any hold, and the credits coming back (CreditsBack;
\* Supervisor::creditsAvailable) lift it, but never a hold for a sign-in (sh) or a missing login (nocred) held with it.
\* A hold for a sign-in that comes after it replaces it (NoCredential, the credential's "none"). The person's restart
\* keeps it and gives its owed start past it alone (RelaunchedBy, PastCredits). CreditsHolds says whether an instance
\* takes it: FALSE here, so that the instances before it keep their state spaces, and the code's trace, whose walk has
\* no wall clock and so no reset ahead, binds ch FALSE at every step; MCSupervisorRestartAICredits.cfg and the witness
\* WSupRestartPastSignIn.cfg turn it on. Going out counts as a change (switches).
CreditsHolds == FALSE
CreditsOut ==
    /\ CreditsHolds
    /\ ~s.ch
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Advance([Fresh EXCEPT !.blocked = TRUE, !.ch = TRUE])
CreditsBack ==
    /\ CreditsHolds
    /\ s.ch
    /\ UNCHANGED <<sent, restarts, switches>>
    /\ s' = Advance([Fresh EXCEPT !.ch = FALSE, !.blocked = s.sh \/ s.nocred])

\* The session's limit changed (lim: its AI is limited to its directory, from the files; Supervisor::setLimited).
\* Tightened while a turn runs on a driver started without the limit (dlim, the ghost of `--limit cwd`), that turn is
\* stopped at once, as the person's stop does, with a notice; the driver is then ended once no turn is open (Retire's
\* OtherLimit) and the next starts limited. Loosened, the open turn finishes as it started. It counts as a change.
\* LimitChanges (defined with the messages) says whether an instance takes it.
\* A swap's adoption takes this same step when the image swapped to reads another limit than the image before held
\* (docs/builds.md "The swap"; Supervisor::adopted after Supervisor::adopt): the code before held the adopted turn
\* to nothing, and it ran on weaker (witness WSupAdoptKeepsWeaker).
SetLimitWith(Sl(_, _), v) ==
    /\ LimitChanges
    /\ v # s.lim
    /\ switches < MaxSwitches
    /\ switches' = switches + 1
    /\ UNCHANGED <<sent, restarts>>
    /\ s' = Sl(Fresh, v)
\* The stop is the server's, not the person's: the AI is told to go on, the server's prompt for this change put first
\* among the waiting prompts in the same step (unless the server's prompt is there already), so that whatever ends the
\* turn the next driver, started limited, is sent it (Supervisor::stopWeaker; ServerStopTold). Tells is TRUE; the
\* witness WSupLimitStopUntold replaces it with FALSE, the code before 2026-11-30, which left the AI stopped until
\* someone nudged it (Stella, 2026-11-30).
LimitStopTells == TRUE
LimitSet(x, v) ==
    LET y == [x EXCEPT !.lim = v]
        z == [Fx(y, E("N", 0, 0)) EXCEPT !.phase = "stopping", !.stops = RecordOutput(@, y.open)]
    IN
    Advance(IF v /\ ~y.dlim /\ y.phase = "working"
            THEN IF LimitStopTells /\ ~FirstIsServers(z) THEN PutFirst(z, LimitStopOf(switches + 1)) ELSE z
            ELSE y)
SetLimit(v) == SetLimitWith(LimitSet, v)

\* The session's AI is taken out of ais.json (a reload; Supervisor::setPresent). Rm stops what runs: the open
\* turn gets the person's stop (StopOpen), and a starting driver, with no turn open, is ended at once, never counted as
\* a failed start; then what follows every step, whose Retire ends an idle driver and whose Take and StartDriver do
\* nothing while the AI is out. The waiting prompts and the queue are kept. The limit is a change of its own
\* (SetLimit): an AI out of the files reads limited (registry.h limitedFor), and one put back gets its record's.
RemoveAIA(Rm(_), A(_)) ==
    /\ s.known
    /\ ~s.absent
    /\ s.rm < MaxRemovals
    /\ Keep
    /\ s' = A(Rm([Fresh EXCEPT !.absent = TRUE, !.rm = @ + 1, !.removing = TRUE]))
Removed(x) ==
    CASE Working(x)              -> StopOpen(x)
      [] x.phase = "starting"    -> [QuietEnd(x) EXCEPT !.retiring = TRUE]
      [] OTHER                   -> x
\* A swap's adoption where the image swapped to finds the AI no longer in ais.json takes this same stop
\* (Supervisor::adopted).
RemoveAIWith(Rm(_)) == RemoveAIA(Rm, Advance)
RemoveAI == RemoveAIWith(Removed)

\* The AI is put back in ais.json: what waits goes on (the oldest queued prompt is taken, a driver started). A
\* list applied while none is held is Learn's, not this.
AddBackA(A(_)) ==
    /\ s.known
    /\ s.absent
    /\ Keep
    /\ s' = A([Fresh EXCEPT !.absent = FALSE])
AddBack == AddBackA(Advance)

\* The recovery owed, its backoff passed (Supervisor::recover): with no driver or an idle one, starting not held back,
\* the server running, the instance here, the AI in ais.json and a driver configured. The failure shown is cleared.
\* Working, the AI is also told to go on: the server's prompt for this recovery first among the waiting prompts (unless
\* the server's prompt is there already), a system prompt that shows nothing, and an idle driver ended quietly, never counted
\* as a failed start, so that a fresh one resumes the harness session.
Recovered(x, w) ==
    IF w
    THEN LET r == RecoverOf(x.rcs)
             y == IF x.waiting # <<>> /\ Head(x.waiting) \in ServerPrompts THEN x
                  ELSE PutFirst(x, r)
         IN IF y.phase = "idle" THEN [QuietEnd(y) EXCEPT !.retiring = TRUE] ELSE y
    ELSE x
Recover ==
    /\ s.owe
    /\ s.phase \in {"none", "idle"}
    /\ ~s.blocked /\ ~s.down /\ s.here /\ ~s.absent /\ ~s.unconf
    /\ Keep
    /\ s' = Advance(Recovered([Fresh EXCEPT !.owe = FALSE, !.owework = FALSE, !.rec = @ + 1, !.rcs = @ + 1,
                                            !.crashed = FALSE, !.errored = FALSE, !.thr = FALSE], s.owework))

\* The window of the recoveries run passes, with nothing owed and the AI well: they are forgotten.
ForgetRecoveries ==
    /\ s.rec > 0 /\ ~s.owe /\ ~s.crashed /\ ~s.errored
    /\ Keep
    /\ s' = [Fresh EXCEPT !.rec = 0]

\* The swap (docs/builds.md, "The swap"; src/server/drivers.cpp Drivers::adopt): a newer build's image adopts the
\* driver alive as it is, and that driver keeps running the build it was started from (its code, its tool schemas and
\* the helper paths it was told at its hello) for as long as it lives. Adopt marks it stale and changes nothing else
\* (models/handover/Handover.tla SwapKeepsWork); a driver starting is never adopted (Drivers::swappable), and none
\* while the server stops. ad counts the adoptions (MaxAdopts bounds them, for TLC).
\* Adopting, the server reads two things about the driver (Drivers::adopt, Supervisor::adoptedFromSwap): reports,
\* whether its harness's driver reports every kind of live work the harness runs between turns as child agents or busy
\* (Drivers::harnessReportsWork: the rpc driver's harnesses, whose process lives on between turns only while it says
\* busy; never Claude, whose Monitor watchers and session schedules it does not report), and hold, ais.json's
\* retire_at_idle false for its AI. HarnessKinds and HoldChoices are {TRUE} and {FALSE} but where an instance
\* overrides them (MCSupervisorStale.cfg: both values of each).
HarnessKinds == {TRUE}
HoldChoices == {FALSE}
AdoptWith(R, H) ==
    /\ s.ad < MaxAdopts
    /\ s.procs > 0 /\ s.phase \notin {"none", "starting"}
    /\ ~s.down
    /\ ~s.rl /\ ~s.re    \* what the person's restart owes is not in the swap's record: the swap waits (Drivers::swappable)
    /\ Keep
    /\ \E r \in R, h \in H : s' = [Fresh EXCEPT !.stale = TRUE, !.ad = @ + 1,
                                         !.reports = IF s.stale THEN @ ELSE r, !.hold = h]
Adopt == AdoptWith(HarnessKinds, HoldChoices)

\* A stale driver is retired at its next idle point (Supervisor::retireStale): idle, no turn open, nothing waiting to be
\* written, no continuation owed, no child agent and no work of its harness's own running, the server not stopping.
\* It is ended quietly, as an account change ends one (never counted as a failed start, nothing in the transcript),
\* and the next prompt starts a driver of the server's own build, which resumes the same harness session. Drivers
\* also holds it back while the session's driver waits for the answer to a secret it asked for (Drivers::serve): that
\* is the environment's here, so RetireStale is enabled with StaleQuiet and taken when the server takes it, fairly
\* (SpecStale). RetiresStale is TRUE; the witness WSupStaleNeverRetired replaces it with FALSE, the code before, which
\* left every adopted driver on its old build for as long as it lived. sr is the ghost of a step that retired one.
RetiresStale == TRUE
StaleQuiet(x) ==
    /\ RetiresStale
    /\ x.stale /\ x.phase = "idle" /\ x.open = 0 /\ x.waiting = <<>> /\ x.cont = 0
    /\ ~x.agents /\ ~x.busy /\ ~x.down
    /\ x.reports /\ ~x.hold
StaleEnd(x) == [QuietEnd(x) EXCEPT !.retiring = TRUE, !.sr = TRUE]
RetireStaleWith(Q(_), En(_)) ==
    /\ Q(s)
    /\ Keep
    /\ s' = Advance(En(Fresh))
RetireStale == RetireStaleWith(StaleQuiet, StaleEnd)

\* Work a driver's harness runs that its driver does not report (a Claude Monitor watcher or session schedule; a
\* Codex code-mode cell inside a kept app server is reported, as the kept server's busy): only a harness that does not
\* report all its work (~reports) has any. hidden is the environment's: it starts when the harness starts it, and is
\* taken to run until the process ends (Exited, the start of another), which is the most a retirement could cut. Only
\* a stale driver's is modelled: a driver of the server's own build is never retired at idle.
HiddenWork ==
    /\ s.stale /\ s.procs > 0 /\ ~s.reports /\ ~s.hidden
    /\ Keep
    /\ s' = [Fresh EXCEPT !.hidden = TRUE]
\* The operator changes the AI's retire_at_idle in ais.json and reloads (Supervisor::setRetireAtIdle), where an
\* instance lets the hold change (HoldChoices = BOOLEAN).
SetHoldWith(ok) ==
    /\ ok /\ s.stale
    /\ Keep
    /\ s' = [Fresh EXCEPT !.hold = ~@]
SetHold == SetHoldWith(HoldChoices = BOOLEAN)

\* Every step but the change of limit, with Rf and Ab for the removal and the return: the removal's witness gives its
\* own removal through this.
NextAI(P, Q, St, M(_), Ex, T, R, Se(_), Ac(_), Pl(_, _), Rf, Ab) ==
    \/ P
    \/ SignIn
    \/ \E c \in BOOLEAN : Reconfigure(c)
    \/ Q
    \/ St
    \/ \E m \in Messages(s) : M(m)
    \/ Broken
    \/ Ex
    \/ T
    \/ Shutdown
    \/ R
    \/ \E v \in Settings : Se(v)
    \/ \E a \in Accounts \cup {""} : Ac(a)
    \/ \E d \in Dirs \cup {""}, h \in BOOLEAN : Pl(d, h)
    \/ Rf
    \/ Ab
    \/ RestartUnknown
    \/ \E v \in BOOLEAN : Learn(v)
    \/ Recover
    \/ ForgetRecoveries
    \/ Adopt
    \/ RetireStale
    \/ HiddenWork
    \/ SetHold
    \/ AdminStart
    \/ PersonRestart
    \/ CreditsOut
    \/ CreditsBack

\* Every step but the change of limit, for the limit's witnesses to give their own.
NextCore(P, Q, St, M(_), Ex, T, R, Se(_), Ac(_), Pl(_, _)) ==
    NextAI(P, Q, St, M, Ex, T, R, Se, Ac, Pl, RemoveAI, AddBack)

NextWithPlace(P, Q, St, M(_), Ex, T, R, Se(_), Ac(_), Pl(_, _)) ==
    NextCore(P, Q, St, M, Ex, T, R, Se, Ac, Pl) \/ \E v \in BOOLEAN : SetLimit(v)

NextWithSet(P, Q, St, M(_), Ex, T, R, Se(_), Ac(_)) == NextWithPlace(P, Q, St, M, Ex, T, R, Se, Ac, SetPlace)

NextWithAll(P, Q, St, M(_), Ex, T, R) == NextWithSet(P, Q, St, M, Ex, T, R, SetSetting, SetAccount)

NextWith(P, M(_), Ex, T, R) == NextWithAll(P, QueuePrompt, Stop, M, Ex, T, R)

\* Every step with A in place of Advance: the witnesses of the take, the setting, the account and the place break it
\* through this.
NextAdvance(A(_)) ==
    NextAI(PromptWith(A), QueuePromptWith(A), Stop, LAMBDA m : MessageA(m, Gather, A), ExitA(ExitedWith, A),
               TimeoutA(End, StopTimedOut, A), RestartA(Restarted, A), SetSetting,
               LAMBDA a : SetAccountWith(LAMBDA x, b : A(Switched(x, b)), a),
               LAMBDA d, h : SetPlaceWith(LAMBDA x, e, g : A([x EXCEPT !.dir = e, !.here = g]), d, h),
               RemoveAIA(Removed, A), AddBackA(A)) \/ (\E v \in BOOLEAN : SetLimit(v)) \/ BrokenA(A)

\* Every step with Rm in place of Removed: the removal's witness breaks it through this.
NextRemove(Rm(_)) ==
    NextAI(Prompt, QueuePrompt, Stop, Message, Exit, Timeout, Restart, SetSetting, SetAccount, SetPlace,
               RemoveAIWith(Rm), AddBack) \/ \E v \in BOOLEAN : SetLimit(v)

\* Every step with Tk in place of Take: the take's witnesses break it through this.
NextTake(Tk(_)) == NextAdvance(LAMBDA x : AdvanceWith(Tk, x))

Next == NextWith(Prompt, Message, Exit, Timeout, Restart)

\* The fairness the liveness needs: deadlines pass, KILL ends a driver, a person whose AI's turn never ends stops it
\* (there is no deadline on a working turn, by design), and a recovery's backoff passes.
ExitKilled == s.phase = "ending" /\ s.stage = "killed" /\ Exit
StopWorking == Working(s) /\ Stop
Spec == Init /\ [][Next]_vars /\ WF_vars(Timeout) /\ WF_vars(StopWorking) /\ WF_vars(ExitKilled) /\ WF_vars(Recover)
\* With the stale driver's retirement fair too (MCSupervisorStale.cfg): the instances that adopt no driver
\* (MaxAdopts 0) never enable it, so Spec leaves it out and their liveness checks evaluate no more fair actions.
SpecStale == Spec /\ WF_vars(RetireStale)
\* The spec without fairness, which a finite trace of the code (SupervisorTrace.tla) is checked against.
SafetySpec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Properties

TypeOK ==
    /\ s.phase \in Phases
    /\ s.stage \in Stages
    /\ (s.phase = "ending") = (s.stage # "none")
    /\ s.next \in Nat \ {0}
    /\ s.open \in 0 .. (s.next - 1)
    /\ s.failed \in Nat
    /\ \A i \in 1 .. Len(s.fx) : s.fx[i].k \in Kinds
    /\ \A p \in DOMAIN s.fate : s.fate[p] \in Fates
    /\ sent \in 0 .. Prompts
    /\ s.setting \in Settings
    /\ s.told \in Settings
    /\ (s.procs = 0) => s.told = Default
    /\ s.account \in Accounts \cup {""}
    /\ s.owner \in Accounts \cup {""}
    /\ (s.procs = 0) => s.drv = "" /\ ~s.retiring
    /\ s.crashed \in BOOLEAN
    /\ s.unconf \in BOOLEAN
    /\ s.retiring => s.phase = "ending"
    /\ s.dir \in Dirs \cup {""}
    /\ s.lim \in BOOLEAN /\ s.dlim \in BOOLEAN
    /\ (s.procs = 0) => ~s.dlim
    /\ s.here \in BOOLEAN
    /\ s.summary \in BOOLEAN
    /\ (s.procs = 0) => s.ddir = ""
    /\ (s.session = "") => s.sdir = ""
    /\ s.absent \in BOOLEAN
    /\ s.rm \in 0 .. MaxRemovals
    /\ s.removing \in BOOLEAN
    /\ s.known \in BOOLEAN
    \* A limit refusal waits only while the driver is starting, limited, and never on a driver that runs a turn.
    /\ s.refusing \in BOOLEAN
    /\ s.refusing => s.phase = "starting" /\ s.dlim
    /\ s.mark \in BOOLEAN
    /\ s.errored \in BOOLEAN /\ s.thr \in BOOLEAN /\ s.owe \in BOOLEAN /\ s.owework \in BOOLEAN
    /\ s.owework => s.owe
    /\ s.rec \in 0 .. MaxRecoveries /\ s.rcs \in 0 .. MaxRecovered
    /\ s.owe => ~s.down
    /\ s.agents \in BOOLEAN /\ s.busy \in BOOLEAN /\ s.pend \in BOOLEAN /\ s.lerr \in BOOLEAN
    /\ (s.procs = 0) => ~s.agents /\ ~s.busy
    /\ s.exh \subseteq Accounts
    /\ s.pend => s.cont # 0
    /\ s.cont # 0 => s.open = 0 \/ s.prompt = s.cont
    /\ s.stale \in BOOLEAN /\ s.sr \in BOOLEAN /\ s.ad \in 0 .. MaxAdopts
    /\ s.stale => s.procs = 1
    /\ s.reports \in BOOLEAN /\ s.hold \in BOOLEAN /\ s.hidden \in BOOLEAN
    /\ s.hidden => s.procs = 1 /\ ~s.reports
    /\ s.sh \in BOOLEAN /\ s.adm \in BOOLEAN
    /\ s.rl \in BOOLEAN /\ s.rq \in BOOLEAN /\ s.re \in BOOLEAN /\ s.rf \in BOOLEAN /\ s.rs \in BOOLEAN /\ s.rp \in BOOLEAN
    /\ s.rs => s.procs = 1
    /\ s.re => s.procs = 1
    /\ s.ch \in BOOLEAN /\ (s.ch => s.blocked)

\* Starting is held for a sign-in only while it is held (sh: Supervisor::signInHeld).
SignInHeldIsHeld == s.sh => s.blocked

\* An admin's start never passes a hold for a sign-in, which is the person's alone (AGENTS.md rule 5); and no driver
\* starts while one holds but by the person's own act (a prompt, a queued prompt, a sign-in) or the server's restart:
\* so nothing but the person brings a sign-in card for it (rough edge re-8ef092a8).
AdminNeverPastSignIn ==
    [][/\ s'.adm => ~s.sh
       /\ s.sh /\ s'.procs > s.procs => sent' > sent \/ s'.signin \/ restarts' > restarts \/ (s'.rq /\ s'.rp)]_vars

\* An admin's start mends what it may: the AI no longer shows down.
AdminStartMends == [][s'.adm => ActivityOf(s') # "down"]_vars

\* At most one driver process alive.
OneDriver == s.procs <= 1 /\ (s.procs = 1) = (s.phase # "none")

\* At most one turn open, and only while a driver works on it; every turn written is the open one or ended.
OneTurn ==
    /\ (s.open # 0) = (s.phase \in {"working", "stopping"})
    /\ Cardinality({p \in DOMAIN s.fate : s.fate[p] = "open"}) <= 1
    \* the last write of a prompt (a continuation writes its prompt again, in a later turn)
    /\ \A i \in 1 .. Len(s.written) :
        (s.fate[s.written[i].p] = "open" /\ ~\E j \in i + 1 .. Len(s.written) : s.written[j].p = s.written[i].p)
            => s.written[i].t = s.open /\ s.written[i].p = s.prompt

\* A turn number is never reused and never goes down, across driver and server restarts.
TurnsIncrease ==
    /\ \A i \in 1 .. Len(s.written) : s.written[i].t < s.next
    /\ \A i, j \in 1 .. Len(s.written) : i < j => s.written[i].t < s.written[j].t

\* Each prompt is written to a driver at most once, ever, and once more for each limit that made it the continuation
\* (lims, written only by the limit's own step).
AtMostOnce == \A p \in DOMAIN s.lims : Cardinality({i \in 1 .. Len(s.written) : s.written[i].p = p}) <= 1 + s.lims[p]

\* The queue: each prompt in it once and queued, and every queued prompt in it.
QueueSound ==
    /\ \A i, j \in 1 .. Len(s.queue) : i # j => s.queue[i] # s.queue[j]
    /\ \A p \in DOMAIN s.fate : (s.fate[p] = "queued") = (\E i \in 1 .. Len(s.queue) : s.queue[i] = p)

\* A prompt waits only while the driver cannot take it.
\* An idle driver has nothing waiting, but where what waits is held for the person's choice after a model limit, or for
\* an account that has not hit its limit (Held), with a driver the person's restart started past that hold (rs): it
\* waits with it.
\* A prompt waits at an idle driver only while held: for the person's choice or a continuation's account on a driver a
\* restart started (Held, rs), or by the credits' hold (ch), which sends nothing to the account before its reset
\* (Supervisor::writeNext).
WaitingSound ==
    /\ s.phase = "idle" /\ ~(Held(s) /\ s.rs) /\ ~s.ch => s.waiting = <<>>
    /\ \A i \in 1 .. Len(s.waiting) : s.fate[s.waiting[i]] = "waiting"

\* The failed-start limit holds.
LimitHolds == s.failed <= MaxFailedStarts

\* A stop is written only for the open turn, and at most once for a turn.
StopOnce == \A i, j \in 1 .. Len(s.stops) : i # j => s.stops[i] # s.stops[j]
StopForOpen == [][Len(s'.stops) > Len(s.stops) => Len(s'.stops) = Len(s.stops) + 1 /\ s.open # 0 /\
                                                  s'.stops[Len(s'.stops)] = s.open]_vars
\* A stop with no turn open is written only by the person's stop, to an idle driver whose child agents or harness's own
\* work still run, for the last turn (astop: the turn of such a stop the step wrote, 0 for none).
AgentStopForLast ==
    [][s'.astop # 0 =>
         \/ /\ s'.asked \/ s'.rq
            /\ s.phase = "idle" /\ s.open = 0 /\ (s.agents \/ s.busy)
            /\ s'.astop = s.next - 1
         \* or at the done of a turn the person's restart stopped, for that turn (LeftoverStop)
         \/ s.re /\ s.open # 0 /\ s'.astop = s.open /\ (s'.agents \/ s'.busy)]_vars

\* What the step took from the queue: the prompts in it before and in it no more.
TakenBy(x, y) == {x.queue[i] : i \in 1 .. Len(x.queue)} \ {y.queue[i] : i \in 1 .. Len(y.queue)}

\* A queued prompt leaves the queue only when no turn is open (or the step ended the open one), the oldest first,
\* one per turn: it alone waits, or it is the turn just opened, and it shows as the person's entry.
TakesAtTurnEnd ==
    [][LET taken == TakenBy(s, s') IN
       taken # {} /\ ~s'.rq =>
         /\ taken = {Head(s.queue)}
         /\ s.open = 0 \/ s'.fate[s.prompt] \in {"answered", "cut"}
         /\ s.waiting = <<>>
         /\ \/ s'.waiting = <<Head(s.queue)>> /\ s'.open = 0
            \/ s'.waiting = <<>> /\ s'.prompt = Head(s.queue)
         /\ \E i \in 1 .. Len(s'.fx) : s'.fx[i] = E("P", 0, Head(s.queue))]_vars

\* No effect for a turn that is not open: every entry of a turn is for the turn open before the step, but for the
\* notice of a turn a stop cancelled before it began.
EffectsForOpen ==
    [][\A i \in 1 .. Len(s'.fx) : s'.fx[i].k \in TurnKinds =>
         \/ s'.fx[i].t = s.open /\ s.open # 0
         \/ s'.fx[i] = E("K", 0, 0) /\ s'.asked /\ s.phase = "starting"
         \/ s'.fx[i] = E("K", 0, 0) /\ s'.asked /\ s.open = 0 /\ (s.cont # 0 \/ StopsAgents(s))
         \/ s'.fx[i] = E("K", 0, 0) /\ s'.rq]_vars

\* The prompts a step cancelled: waiting before, cut after (only a stop of a start does that).
CancelledBy(x, y) == {p \in DOMAIN x.fate : x.fate[p] = "waiting" /\ y.fate[p] = "cut"}

\* A stop ends what runs when it arrives: the open turn, by a stop written for it; the turn about to begin while the
\* driver starts, the oldest waiting prompt, cancelled. Finding the turn already stopping, or nothing running, it
\* changes nothing.
StopEndsWhatRuns ==
    [][s'.asked =>
         CASE s.phase = "working"
              -> s' = [s EXCEPT !.fx = <<>>, !.asked = TRUE, !.rq = FALSE, !.rf = FALSE, !.rp = FALSE, !.signin = FALSE, !.removing = FALSE, !.sr = FALSE, !.phase = "stopping",
                                !.stops = Append(@, s.open), !.astop = 0]
           [] s.phase # "working" /\ s.open = 0 /\ s.cont # 0
              -> s'.cont = 0 /\ s'.fate[s.cont] = "cut" /\ s'.stops = s.stops /\ s'.astop = 0
           [] TakesBack(s)
              -> s' = [s EXCEPT !.fx = <<>>, !.asked = TRUE, !.rq = FALSE, !.rf = FALSE, !.rp = FALSE, !.signin = FALSE, !.removing = FALSE, !.astop = 0,
                                !.waiting = Tail(@), !.fate[Head(s.waiting)] = "cut"]
           [] s.phase = "starting" /\ s.waiting # <<>> /\ s.cont = 0
              -> s' = [s EXCEPT !.fx = <<E("K", 0, 0)>>, !.asked = TRUE, !.rq = FALSE, !.rf = FALSE, !.rp = FALSE, !.signin = FALSE, !.removing = FALSE, !.sr = FALSE, !.waiting = Tail(@),
                                !.fate[Head(s.waiting)] = "cut", !.astop = 0]
           [] StopsAgents(s)
              -> s' = [s EXCEPT !.fx = <<E("K", 0, 0)>>, !.asked = TRUE, !.rq = FALSE, !.rf = FALSE, !.rp = FALSE, !.signin = FALSE, !.removing = FALSE, !.sr = FALSE,
                                !.astop = s.next - 1]
           [] OTHER
              -> s' = [s EXCEPT !.fx = <<>>, !.asked = TRUE, !.rq = FALSE, !.rf = FALSE, !.rp = FALSE, !.signin = FALSE, !.removing = FALSE, !.sr = FALSE, !.astop = 0]]_vars

\* No stop is kept for later: a stop is written, or a turn cancelled, only in the step of the person's stop that
\* found it running, or in the step that tightened the limit under it (SetLimit), or in the step that took the AI
\* out of ais.json, for the turn open then. So a stop that found nothing never touches a turn that begins after it.
NoLatchedStop ==
    [][/\ Len(s'.stops) > Len(s.stops) => s'.asked \/ (s'.lim /\ ~s.lim) \/ s'.removing \/ s'.rq
       /\ CancelledBy(s, s') # {} => s'.asked \/ s'.rq \/ (restarts' > restarts /\ s.unconf)]_vars

\* A turn ends only by its done or by a cut with its notice.
EndsAnsweredOrCut ==
    [][s.open # 0 /\ s'.open # s.open =>
         \/ s'.fate[s.prompt] = "answered"
         \/ s'.fate[s.prompt] = "cut" /\ \E i \in 1 .. Len(s'.fx) : s'.fx[i] = E("X", s.open, 0)
         \/ s'.cont = s.prompt /\ s'.fate[s.prompt] = "waiting" /\ s'.lims[s.prompt] = s.lims[s.prompt] + 1]_vars

\* Text gathered for a turn that ends (other than by the server's own crash) goes into the tab before the turn's
\* closing notice.
TextKept ==
    [][s.gathered /\ s.open # 0 /\ s'.open # s.open /\ restarts' = restarts =>
         \E i \in 1 .. Len(s'.fx) : /\ s'.fx[i] = E("F", s.open, 0)
                                    /\ \A j \in 1 .. (i - 1) : s'.fx[j].k \notin {"X", "K"}]_vars

\* No prompt is written to a driver that said it has no credential: it exits next.
NoSendWithoutCredential == [][Len(s'.written) > Len(s.written) => ~s.nocred]_vars

\* A driver is started only when not held back (but by the credits' hold alone, for the start a restart owes:
\* PastCredits), and with --resume the last session id (a start with no driver
\* configured names no program, and resumes nothing).
StartsSound == [][s'.procs > s.procs => (~s'.blocked \/ PastCredits(s')) /\ s'.resumed = IF s'.unconf THEN "" ELSE s'.session]_vars

\* A driver starts on the session's setting as it is then (--model and --effort), so that one started again (a
\* handover, a resume) is told no model after its start: the harness shows a change after its start in the conversation
\* as the person's /model (docs/roadmap.sexp, t-takeover-no-interrupt). Only the person's own change is ever told later.
StartsOnSetting == [][s'.procs > s.procs => s'.told = IF s'.unconf THEN Default ELSE s'.setting]_vars

\* A send is written with the setting the session has when it is written: a change applies from the next turn.
WrittenWithSetting ==
    [][Len(s'.written) > Len(s.written) => \A i \in (Len(s.written) + 1) .. Len(s'.written) :
                                               s'.written[i].v = s'.setting]_vars

\* A change of the setting never changes a turn in progress: no line is written, no driver started, no turn opened or
\* ended, no entry made (an idle driver told a field it clears may be ended, quietly).
SettingLeavesTurn ==
    [][s'.setting # s.setting =>
         /\ s'.written = s.written /\ s'.open = s.open /\ s'.waiting = s.waiting /\ s'.fx = <<>>
         /\ s'.procs = s.procs /\ (s'.phase # s.phase => s'.phase = "ending" /\ s'.retiring)]_vars

\* A send is written only to a driver started under the session's account as it is then.
NoSendOnOldAccount == [][Len(s'.written) > Len(s.written) => s'.drv = s'.account]_vars

\* A change of the account never ends a turn: the driver is ended only once no turn is open.
AccountKeepsTurn == [][s'.account # s.account => s'.open = s.open /\ s'.written = s.written]_vars

\* A send is written only to a driver started in the session's directory, on this machine.
NoSendInOldPlace == [][Len(s'.written) > Len(s.written) => s'.ddir = s'.dir /\ s'.here]_vars

\* A change of the place never ends a turn: the driver is ended only once no turn is open.
PlaceKeepsTurn == [][s'.dir # s.dir \/ s'.here # s.here => s'.open = s.open /\ s'.written = s.written]_vars

\* No session keeps running with a weaker limit than its AI's: a driver started without the limit, while the
\* session is limited, runs no turn; it is starting (nothing runs yet), stopping or being ended. Tightening under an
\* open turn stops it in the same step.
NeverWeaker == (s.procs > 0 /\ s.lim /\ ~s.dlim) => s.phase \in {"starting", "stopping", "ending"}
\* A send is written only to a driver started under the session's limit or a stricter one.
NoSendWeaker == [][Len(s'.written) > Len(s.written) => (s'.lim => s'.dlim)]_vars
\* Loosening never ends a turn: the driver started limited finishes it, and is ended once no turn is open.
LooseningKeepsTurn == [][s.lim /\ ~s'.lim => s'.open = s.open /\ s'.written = s.written /\ s'.stops = s.stops]_vars

\* A driver resumes a harness session only in the directory it was made in.
ResumesItsDir == [][s'.procs > s.procs /\ s'.resumed # "" => s.sdir = s'.ddir]_vars

\* A resume ID is sent only to a driver running under the account that reported it.
ResumesItsAccount == [][s'.procs > s.procs /\ s'.resumed # "" => s.owner = s'.drv]_vars

\* A harness session dropped from a conversation with turns owes a summary, and the next send carries what is owed,
\* once.
SummaryOwed == [][s.session # "" /\ s'.session = "" /\ s.next > 1 /\ restarts' = restarts => s'.summary]_vars
\* A continuation's send always carries the conversation so far (Config::continuationContext, the summary that
\* Drivers::config gives it), owed or not.
SummaryCarried ==
    [][Len(s'.written) > Len(s.written) =>
         s'.written[Len(s'.written)].sum = (s.summary \/ s.cont # 0) /\ ~s'.summary]_vars

----------------------------------------------------------------------------
\* Idle (steady dark blue) is "waiting for the person": nothing runs, nothing waits, and nothing queued will be taken
\* without them (or the server is stopping, and takes nothing).
IdleWaitsForPersonWith(A(_)) ==
    A(s) = "idle" => /\ s.open = 0
                     /\ s.waiting = <<>>
                     /\ s.phase \in {"none", "idle", "ending"}
                     /\ s.queue = <<>> \/ s.down
IdleWaitsForPerson == IdleWaitsForPersonWith(ActivityOf)

\* An AI with no driver configured shows down (steady red), never idle: a prompt to it reaches no driver, and
\* nothing queued is taken. Only work still running (a turn open, a prompt waiting, a driver starting) shows busy.
NoDriverShowsDownWith(A(_)) ==
    s.unconf /\ s.open = 0 /\ s.waiting = <<>> /\ s.phase # "starting" /\ ~s.agents /\ ~s.busy /\ s.cont = 0 =>
        A(s) = "down"
NoDriverShowsDown == NoDriverShowsDownWith(ActivityOf)

\* A driver that ends without being asked to (not ended for an account change, a setting, a missing credential or the
\* server stopping) never leaves the AI showing idle: it shows down, or busy when the work goes on (a prompt
\* waits, so another starts). Each step's half takes the activity as an argument, for the witnesses; the property
\* itself has its [] at the top, the only form TLC checks.
CrashShowsDownStep(A(_)) ==
    s'.procs < s.procs /\ s.phase # "ending" /\ restarts' = restarts => A(s') \in {"down", "busy"}
CrashShowsDown == [][CrashShowsDownStep(ActivityOf)]_vars

\* Down (red) never quietly turns into idle: it leaves only for busy (the person's prompt, a queued one, a start), when
\* a driver says hello, when the AI's driver is configured again, when its instance is on this machine again, when
\* its account signs in, when its AI is back in ais.json, when an AI with fleet admin starts it again (AdminStart), when
\* the person restarts it (PersonRestart), or by a restart or the server stopping.
DownLeavesByWorkStep(A(_)) ==
    A(s) = "down" /\ A(s') = "idle" =>
        \/ s.phase = "starting" /\ s'.phase = "idle"
        \/ s'.signin
        \/ s'.adm
        \/ s'.rq
        \/ s.unconf /\ ~s'.unconf
        \/ ~s.here /\ s'.here
        \/ s.absent /\ ~s'.absent
        \/ restarts' > restarts
        \/ s'.down
        \/ s.pend /\ ~s'.pend
        \/ s'.rcs > s.rcs
DownLeavesByWork == [][DownLeavesByWorkStep(ActivityOf)]_vars

\* Liveness: every prompt accepted (sent or queued) is eventually answered or cut, or waits while starting drivers is
\* held back (until the person's next prompt), while the AI has no driver configured (until it has one again),
\* while the instance is on another machine (until it is here again), while the AI is out of ais.json (until it
\* is back), or while the server is stopping (the prompt is durable, for the next server).
SettlesFor(p) ==
    s.fate[p] \in {"queued", "waiting", "open"} ~>
        (s.fate[p] \in {"answered", "cut"} \/ s.blocked \/ s.unconf \/ ~s.here \/ s.absent \/ s.down \/ s.pend \/
         Awaiting(s))
Settles == \A p \in 1 .. Prompts : SettlesFor(p)
\* Settles in two halves, the odd prompts and the even: SettlesOdd /\ SettlesEven is Settles for any Prompts. TLC's
\* liveness check of the halves, each alone, takes well under half the time of the whole (MCSupervisorSwitch.cfg, two
\* prompts, on four cores of a loaded host: one prompt 38.7 s, both 94.2 s), so CI checks them in shards of their own
\* (tests/server/CMakeLists.txt, SPLIT).
SettlesOdd == \A p \in {q \in 1 .. Prompts : q % 2 = 1} : SettlesFor(p)
SettlesEven == \A p \in {q \in 1 .. Prompts : q % 2 = 0} : SettlesFor(p)

----------------------------------------------------------------------------
\* The AI out of ais.json.

\* While the AI is out nothing runs for it: no driver starts, idles or works; a turn still open is the one being
\* stopped, its stop written.
AbsentRunsNothing ==
    s.absent => /\ s.phase \in {"none", "stopping", "ending"}
                /\ s.open # 0 => s.stops # <<>> /\ s.stops[Len(s.stops)] = s.open

\* While the AI is out no driver starts and no prompt is written to one.
AbsentStartsNothing == [][s'.absent => s'.procs <= s.procs /\ Len(s'.written) = Len(s.written)]_vars

\* While the AI is out (and in the step that takes it out) nothing leaves the queue, no prompt becomes waiting (not
\* even one queued and taken in the same step), and no waiting prompt is cancelled: the person's prompts are kept for
\* its return. The person's stop of a turn the server is stopping takes back the server's prompt to go on (TakeBack):
\* that one is the server's, not the person's, and is no longer owed.
AbsentKeepsPrompts ==
    [][s'.absent /\ ~s'.rq => /\ TakenBy(s, s') = {}
                    /\ \/ CancelledBy(s, s') = {}
                       \/ restarts' > restarts /\ s.unconf
                       \/ s'.asked /\ CancelledBy(s, s') \subseteq LimitStops
                    /\ \A p \in 1 .. Prompts : s'.fate[p] = "waiting" => s.fate[p] = "waiting"]_vars

\* Once the AI is out, its driver is in time gone (its stopped turn ended, by its done or the stop's deadline), or
\* the AI is back.
AbsentEnds == s.absent ~> (~s.absent \/ s.phase = "none")

----------------------------------------------------------------------------
\* No AIs list held.

\* An AI not known to be in the list never has a prompt written to its driver: none is written while the server
\* holds no list, nor in the step that applies one, unless that list has the AI.
NoSendUnknown == [][Len(s'.written) > Len(s.written) => s.known /\ s'.known /\ ~s'.absent]_vars

\* While no list is held the AI reads out, and nothing runs for it.
UnknownRunsNothing == ~s.known => s.absent /\ s.procs = 0 /\ s.open = 0

----------------------------------------------------------------------------
\* The interrupted AI told to go on (models/ResumeInterrupted.tla is the abstract model of the same rule).

\* A restart writes the server's prompt exactly when the AI was working as the server before it stopped, first among
\* the waiting prompts; and only a restart writes it.
ResumedOnRestart ==
    [][LET r == ResumeOf(restarts') IN
       /\ restarts' > restarts =>
            /\ (s'.fate[r] # "unsent") = Tells(s)
            /\ ~s'.mark
       /\ restarts' = restarts => \A q \in Resumes : s'.fate[q] = "unsent" => s.fate[q] = "unsent"]_vars

\* Work owed a recovery is never dropped by the server going away: a stop keeps the mark, and a restart (after a stop
\* or a crash) writes the server's prompt. Stated on the owed recovery itself, not on Interrupted, so that a mark that
\* forgets it (WSupOwedWorkLost) is rejected.
OwedWorkSurvives ==
    [][/\ (~s.down /\ s'.down /\ s.owe /\ s.owework) => s'.mark
       /\ (restarts' > restarts /\ s.owe /\ s.owework) => s'.fate[ResumeOf(restarts')] # "unsent"]_vars

\* Each of the server's prompts is written at most once (AtMostOnce), at most one waits at a time (a restart's, a limit
\* stop's or a recovery's), and at most one runs. One may wait while another runs: the server stopped the turn that
\* runs one (LimitSet), and the AI is told to go on from that stop too.
OneResumeAtATime ==
    /\ Cardinality({q \in ServerPrompts : s.fate[q] = "waiting"}) <= 1
    /\ Cardinality({q \in ServerPrompts : s.fate[q] = "open"}) <= 1

\* Every stop the server writes for its own reasons (a limit tightened under the turn) leaves the server's prompt
\* first among the waiting prompts, in the same step: the AI is told to go on, with nobody's nudge (Glenn,
\* 2026-11-30). The person's stop and the AI taken out of ais.json (the person's own edit) are not the server's.
ServerStopTold ==
    [][Len(s'.stops) > Len(s.stops) /\ ~s'.asked /\ ~s'.removing /\ ~s'.rq => FirstIsServers(s')]_vars

\* A turn the person stopped is never told to go on: the person's stop leaves no server prompt waiting that it found
\* none of, and takes back one the server's stop of the same turn put first.
PersonStopNotResumed ==
    [][s'.asked /\ s.phase \in {"working", "stopping"} /\ s.open # 0 =>
         \A q \in LimitStops : s'.fate[q] # "waiting"]_vars

\* Child agents and the harness's own work are never dropped by the server going away: a stop keeps the mark for them,
\* as for a turn open (Supervisor::markWorking). Stated on the reports themselves, so that a stop whose mark forgets
\* them (WSupAgentsForgotten) is rejected. But for the person's restart under way (re): it ends them with the driver.
AgentsSurviveStop == [][~s.down /\ s'.down /\ (s.agents \/ s.busy) /\ ~s.re /\ ~s.rl => s'.mark]_vars

\* The mark is only ever held while the server stops or after it stopped: a server that runs reads the work itself.
MarkOnlyWhenStopped == s.mark => s.down

\* The person's switch of account tells the AI to go on exactly when it is the one prompt owed (SwitchTells): the step
\* that changes the account writes the server's prompt for that change, once, then and only then; never with a turn
\* open, a continuation owed or anything waiting. NoSystemPromptAsPerson keeps it off the person's entries.
SwitchContinues ==
    [][s'.account # s.account => (s'.fate[SwitchOf(switches')] # "unsent") = SwitchTells(s, s'.account)]_vars

\* A system prompt never becomes a person entry (Glenn, 2026-11-30: "standardize this so it follows the other pass
\* \"Please continue\""): no step appends the server's prompt as the person's, so the transcript shows the AI's turn
\* alone, as for a wake.
NoSystemPromptAsPerson ==
    \A i \in 1 .. Len(s.fx) : s.fx[i].k = "P" => s.fx[i].p \notin ServerPrompts

----------------------------------------------------------------------------
\* A broken session recovers by itself.

\* Red with no recovery owed only after repeats: the AI shows down for a failure (a crash, a turn's error) with no
\* recovery owed for it only once the window's recoveries are spent (or, for TLC, the behaviour's); while one is owed it
\* shows down too (BrokenNeverBusy), and the recovery runs (RecoveryRuns). Every other down says why itself: starting
\* held back, no driver configured, the instance elsewhere, the AI out of ais.json, the server stopping, a turn's usage
\* or model limit (lerr), which the code owes no recovery (Supervisor::receive, turnErrorRecovers_): no broken session
\* but an account out of its quota, whose own paths (rotation, the person's choice) go on from it, red until the next
\* turn opens, a model limit waiting for the person's choice (pend), and a turn's rate limit or overload (thr), owed no
\* recovery either (NoRecoveryForThrottle): the harness has retried it already, and the AI shows down until the person's
\* next prompt.
RedOnlyAfterRepeatsWith(A(_)) ==
    A(s) = "down" /\ ~s.owe /\ ~s.blocked /\ ~s.unconf /\ s.here /\ ~s.absent /\ ~s.down /\ ~s.pend /\ ~s.lerr /\
    ~s.thr => s.rec >= MaxRecoveries \/ s.rcs >= MaxRecovered
RedOnlyAfterRepeats == RedOnlyAfterRepeatsWith(ActivityOf)

\* A broken session never shows busy (Glenn, 2026-11-29: "if the session is broken, just make the cursor red. the
\* end."): a driver that failed and has not said hello since, or a turn that ended in an error, a recovery owed or not,
\* with no work running (no turn open, no harness work, no driver starting, nothing waiting that a driver will take),
\* shows down in the step it broke and until work runs, while the recovery owed runs underneath (Supervisor::activity).
\* The witness WSupOwedBusy (OwedShowsBusy) shows a recovery owed as busy and must be rejected.
WorkRuns(x) ==
    x.open # 0 \/ x.busy \/ x.phase = "starting" \/ ((x.waiting # <<>> \/ x.cont # 0) /\ ~x.pend /\ x.here /\ ~x.absent)
BrokenNeverBusyWith(A(_)) ==
    ((s.crashed /\ ~s.down) \/ s.errored) /\ ~WorkRuns(s) => A(s) # "busy"
BrokenNeverBusy == BrokenNeverBusyWith(ActivityOf)

\* A turn's rate limit or overload is owed no recovery: nexus tries nothing again on top of the harness's own retries.
\* What comes to be owed while it stands is a driver that failed (Abandon), never the throttled turn's Close.
NoRecoveryForThrottle == [][s.thr /\ ~s.owe /\ s'.owe => s'.crashed]_vars

\* A recovery owed runs, or is settled by a turn that opens, unless what keeps it is the person's or the server's: the
\* hold on starting, the AI out of ais.json or elsewhere, no driver configured, the server stopping.
RecoveryRuns == s.owe ~> (~s.owe \/ s.blocked \/ s.absent \/ ~s.here \/ s.unconf \/ s.down)

\* The server's prompt of a recovery is written only by a recovery owed for work: a Recover step of one owed so.
RecoveryOnlyForWork ==
    [][\A q \in Recovers : s.fate[q] = "unsent" /\ s'.fate[q] # "unsent" => s.owe /\ s.owework /\ s'.rcs = s.rcs + 1]_vars

----------------------------------------------------------------------------
\* A driver adopted from an older build.

\* Retiring a stale driver never cuts work: the step that retires one (sr) leaves no turn open and cuts none, ends no
\* child agent or harness work, reported or not (hidden), and marks nothing crashed (so it never shows red or owes a
\* recovery).
StaleRetireNeverCutsWork ==
    s.sr => /\ s.open = 0
            /\ ~s.agents /\ ~s.busy /\ ~s.hidden
            /\ ~s.crashed
            /\ \A i \in 1 .. Len(s.fx) : s.fx[i].k # "X"

\* A stale driver is eventually gone (its replacement, when one starts, is of the server's build), unless child agents
\* or its harness's own work keep it: those run on until they end, and it is retired at the idle point after them. A
\* driver whose harness does not report all its work, or whose AI is held (retire_at_idle false), is kept until it
\* ends of itself (its next natural restart).
StaleEventuallyFresh == s.stale ~> (~s.stale \/ s.agents \/ s.busy \/ ~s.reports \/ s.hold)

----------------------------------------------------------------------------
\* The person's restart of the AI's driver (PersonRestart).

\* A restart leaves the person's stop's blank slate (BlankStop): nothing waits for the driver, nothing is queued, no
\* continuation is owed with no turn open, and the step writes no prompt (it opens no turn).
RestartLeavesBlankSlate ==
    [][s'.rq => /\ s'.waiting = <<>> /\ s'.queue = <<>>
                /\ s'.open = 0 => s'.cont = 0
                /\ Len(s'.written) = Len(s.written)]_vars

\* A restart starts a driver, or says it could not: where one may start, a start is owed (rl) or given in the step;
\* where none may, the step says so (rf), and only then.
RestartStartsUnlessItCannot ==
    [][s'.rq => /\ CanStart(s) => s'.rl \/ s'.phase = "starting" \/ (s'.rf /\ ~s'.rp /\ s.sh)
                /\ ~CanStart(s) => s'.rf /\ ~s'.rl]_vars

\* A driver that exits while the restart stops its turn is no crash and owes no recovery (review of 194646b1).
RestartExitNoCrash ==
    [][s.re /\ s.phase = "stopping" /\ s'.procs < s.procs /\ restarts' = restarts => ~s'.crashed /\ ~s'.owe]_vars

\* The driver a restart owes is given only by a start (or forgotten by the server's own restart, which owes none):
\* never dropped silently.
RestartOwedOnlyByStart ==
    [][s.rl /\ ~s'.rl => s'.phase = "starting" \/ restarts' > restarts \/ s'.rf]_vars

\* A restart's driver is started, or its start said to have failed: what it owes leaves (RestartOwedOnlyByStart)
\* unless the server stops, which owes none to the next. So it never holds a swap for long (Adopt waits on rl).
RestartRelaunches == s.rl ~> (~s.rl \/ s.down)
=============================================================================
