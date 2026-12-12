------------------------------ MODULE StopGrey ------------------------------
(***************************************************************************)
(* Stop means grey (Glenn, 2026-12-09: "when I close all AI sessions tabs, *)
(* or go /stop, or go cmd-ESC, the AI should *stop* and show a grey pip.   *)
(* Instead it holds on blue"; 2026-11-30: "It's vitally important that I  *)
(* can trust the grey prompt literally means 'This AI is stopped and       *)
(* waiting for input'").                                                   *)
(*                                                                         *)
(* One AI with sessions S. Each session's cursor is blue while work is     *)
(* live in it (src/server/supervisor.cpp Supervisor::activity; the hub's  *)
(* passive waits, src/server/drivers.cpp Drivers::waitingInSession): its  *)
(* turn (open, or being stopped), its sub-agents or harness background     *)
(* programs (agents), a self-wake pending for it (wake), or a ledger       *)
(* declaration (nexus_own, an automatic nexus_ssh job) made in its current *)
(* conversation (cur). A declaration made in a conversation the person     *)
(* has since started fresh (old: /clear, the fresh session /close all     *)
(* leaves) stays on the ledger and holds nothing blue (docs/coming-back.md: *)
(* "A fresh conversation gets none of it"; Hub::conversationStart). The   *)
(* AI's last tab closed, and /stop all, are the blank slate: they drop it. *)
(*                                                                         *)
(* The person's stop paths: Stop (Command-Escape, /stop, /stop all: a    *)
(* stop of every live session of the AI, and the blank slate), CloseEvery *)
(* (every session tab of the AI closed: the blank slate), and Clear (the  *)
(* conversation started fresh: its driver ends, and with it the turn and  *)
(* the sub-agents). An archive's own stop of one tab of several stops no  *)
(* AI and is not modelled here.                                            *)
(* `stopped` is a ghost: the person's stop completed in the session and    *)
(* nothing opened a turn since.                                            *)
(*                                                                         *)
(* Tabula rasa (Glenn, 2026-12-10, ~05:05 ET: "stop clears queued        *)
(* prompts" / "its a blank slate. tabula rasa." / "It means stop          *)
(* everything. The only thing not done is clearing the context."): every  *)
(* stop of the person's is the blank slate. This supersedes "What a plain *)
(* stop keeps ... the prompts queued for the next turn (TurnStop.tla      *)
(* StopKeepsQueue)": the plain Stop action and StopKeepsQueue are gone,   *)
(* and Stop is the one action for Command-Escape, /stop and /stop all.    *)
(* `psteer` is the person's words written into the open turn and not yet *)
(* taken in (Supervisor::written_): given back at the turn's end they     *)
(* open the next one (Finish), but the blank slate drops them with the    *)
(* queue (Supervisor::giveBack of the blank slate's turn; dropped here at *)
(* the stop, which the person's acting alone can follow). `htimer` is a   *)
(* timer or task the harness keeps in its own process (Glenn, 2026-12-10: *)
(* "If the AI has any tasks or timers set in their own harness for the    *)
(* session being stopped, they are cleared on /stop"): it fires a turn by *)
(* itself, whatever nexus holds (HarnessFires), so the blank slate ends   *)
(* the harness's process (Supervisor::retire), and with it the timer; the *)
(* next prompt resumes the session (its context is not modelled here).    *)
(*                                                                         *)
(* Fault, one bug each, for its reversed witness (witnesses/WStopGrey...):   *)
(*   "oldHoldsBlue"     the code before this change: a declaration of a   *)
(*                      cleared conversation held the session blue        *)
(*                      (Emma's session 125, 2026-12-09, an hour with no  *)
(*                      driver): StopMeansGrey                            *)
(*   "stopAllShownOnly" /stop all stopped the session the tab shows only, *)
(*                      as any word after /stop did: StopAllEndsEvery     *)
(*   "noSweep"          an automatic nexus_ssh declaration released only  *)
(*                      by the AI's own wait (Emma, Johnny, Stella held   *)
(*                      blue for hours on finished jobs): FinishedReleased *)
(*   "killedRunning"    a job whose wrapper died with no exit read as     *)
(*                      running for ever (Johnny's own-30, own-13):       *)
(*                      FinishedReleased                                  *)
(*                                                                         *)
(* The blank slate (Glenn, 2026-12-09, 15:15 ET, "Yes fine" to the       *)
(* proposal; his words: "I want to get it back to a blank slate when I go  *)
(* /stop, when I go and close all sessions, or I go /stop all, I expect   *)
(* the same blank slate after all tabs are closed."): /stop all (Stop)     *)
(* and closing every session tab of the AI (CloseEvery) run one shared     *)
(* server action, BlankSlate (Hub::blankSlate): every turn of the AI ends  *)
(* at the harness, its queued prompts are dropped, its self-wakes are      *)
(* cancelled, its declarations are dropped, its sub-agents and background *)
(* programs are stopped, and nothing re-arms a turn by itself; the pip    *)
(* goes grey once the stopped turns are done; and since 2026-12-10 plain  *)
(* Stop (Command-Escape, /stop) is the same. `blank` is a ghost: a blank   *)
(* slate was made and the person has not prompted since.                   *)
(*                                                                         *)
(* Faults of the blank slate, one each, each with its reversed witness:   *)
(*   "blankKeepsQueue"  the queue kept: BlankSlateEmpty                    *)
(*   "blankKeepsWake"   a self-wake kept: BlankSlateEmpty                  *)
(*   "blankKeepsOwn"    a declaration kept: BlankSlateEmpty                *)
(*   "blankKeepsAgents" sub-agents of a session at rest left: BlankSlateEmpty *)
(*   "blankKeepsSteer"  the person's words written into the stopped turn  *)
(*                      kept, given back as the next turn: BlankSlateEmpty *)
(*   "blankKeepsHarnessTimer" the harness's own timer (a Claude Code cron, *)
(*                      a /loop wakeup) kept through the stop, which      *)
(*                      fires a turn of the harness's own while the AI is *)
(*                      stopped: NoTurnWhileStopped, BlankSlateEmpty      *)
(*   "plainStopKeepsQueue" the plain stop before 2026-12-10: the session   *)
(*                      on screen only, its queue kept, which opened the   *)
(*                      next turn while the AI was stopped:                *)
(*                      NoTurnWhileStopped                                 *)
(*   "blankLosesMail"   closing every tab left another AI's message,      *)
(*                      waiting for the next turn, in the archive: MailKept *)
(*                                                                         *)
(* Another AI's message (mail) waits for a session's next turn (its AI    *)
(* available, a turn running): /stop all keeps it in its open session;     *)
(* closing every tab carries it to the session that remains, the fresh     *)
(* one (Johnny's review of #1223, the coordinator's decision, 2026-12-09). *)
(* Either way it is given, as any new message is: another AI's act, which *)
(* ends the blank slate as the person's does. `pending` is a ghost: the   *)
(* messages sent and not yet given.                                        *)
(*                                                                         *)
(* Each declaration is of a job (job): running, exited, or killed (its    *)
(* wrapper died before it wrote an exit code). The driver's sweep         *)
(* (broker_tools.sweep_ssh_jobs, broker.ts sweepSshJobs) releases one whose *)
(* job has ended, at each turn's start and end and every 10 minutes while *)
(* any is held: weakly fair here. One declaration a session, for size.    *)
(*                                                                         *)
(* Stay stopped (Glenn, 2026-12-09 evening ET: "When I go /stop I want     *)
(* everything to end. No timers. Don't wake up unless I talk to you. Also, *)
(* I don't want other AIs to wake up that AI on messaging. I want to be    *)
(* able to say -- stop this AI now." / "stay stopped." / "this way AIs     *)
(* aren't wasting tokens and time when there is nothing to do."; and       *)
(* 2026-12-10, of an AI out of credits: "I always want to see the grey     *)
(* pip, even if out of credits."; "if an AI is waiting on a process or     *)
(* some job actively, they should stay blue for the duration of that       *)
(* wait."). `stoppedAI` is the AI's stopped state (Hub::stopped, the       *)
(* store's "nexus:stopped:<ai>"): set by Stop and CloseEvery,             *)
(* cleared only by the person's prompt (Prompt, Queue). While it is set no *)
(* turn opens by itself: a self-wake and another AI's message are held,    *)
(* never lost, and given once the person prompts (WakeFires, MailOpens,    *)
(* MailGiven read OpensByItself, sync::opensByItself). The pip and the     *)
(* waking read the same flag (re-d8dd5c9e): what is only pending (a wake,  *)
(* a declaration) shows the AI at work only while it may open a turn by    *)
(* itself and the account is not out of credits (PendingShows,             *)
(* sync::pendingShowsWork); what runs (a turn, a sub-agent or background   *)
(* program) always shows (LiveRun). This supersedes the blank slate's     *)
(* "friends' mail is given" of #1223: on both paths it is held now.        *)
(*                                                                         *)
(* Faults of stay-stopped, one each, each with its reversed witness:      *)
(*   "selfWakeFires"    a self-wake, kept through the stop, opens a turn  *)
(*                      while stopped (Johnny, re-91ee85d2):               *)
(*                      NoTurnWhileStopped                                 *)
(*   "peerOpens"        another AI's message opens a turn while stopped:  *)
(*                      NoTurnWhileStopped                                 *)
(*   "declHoldsBlue"    a declaration (or wake), kept through the stop,   *)
(*                      keeps the pip blue (Stella, re-98c75c88):          *)
(*                      StoppedGreyIffNotLive                              *)
(*   "outShowsWorking"  out of credits, what is only pending shows the AI *)
(*                      at work (Aurora, re-5627d95c): StoppedGreyIffNotLive *)
(*   "peerGivenBackOpens" another AI's message written into the turn and  *)
(*                      given back by the stop opens the next turn while   *)
(*                      stopped (Johnny's walk of #1272): NoTurnWhileStopped *)
(*   "whoIdle"          who reads a stopped AI as working or idle, as it  *)
(*                      did before 2026-12-11 (Glenn, 2026-12-10: "All     *)
(*                      friends are stopped except you. You should be able *)
(*                      to see this?"): WhoSaysStopped                     *)
(*                                                                         *)
(* What other AIs read of it (Hub::friends, nexus_bus_status who; and the  *)
(* friend notes, models/FriendPush.tla): stopped whenever the person's stop *)
(* holds, whatever runs, a state of its own beside working and idle         *)
(* (WhoState); its start and its end each change it, so each is told, as  *)
(* the friend-note kind stopped, never as a turn ending (ToldOfStop).     *)
(*                                                                         *)
(* The person's own queue (prompts typed before the stop) no longer opens *)
(* the next turn: the stop drops it (Glenn, 2026-12-10: "stop clears      *)
(* queued prompts", superseding the locked TurnStop.tla StopKeepsQueue),  *)
(* and no turn opens while the AI is stopped, without exception.          *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS S, Fault, MaxMail, HarnessTimers

ASSUME Fault \in {"none", "oldHoldsBlue", "stopAllShownOnly", "noSweep", "killedRunning", "blankKeepsQueue",
                  "blankKeepsWake", "blankKeepsOwn", "blankKeepsAgents", "blankKeepsSteer", "plainStopKeepsQueue", "blankKeepsHarnessTimer",
                  "blankLosesMail", "selfWakeFires", "peerOpens", "declHoldsBlue", "outShowsWorking",
                  "peerGivenBackOpens", "whoIdle", "restartKeepsQueue", "adminRestartReleases", "dropsSilently"} /\
       S # {} /\ MaxMail \in Nat /\ HarnessTimers \in BOOLEAN

VARIABLES turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out, steered,
          psteer, htimer, gone, told

\* gone: other AIs' messages the blank slate dropped (the person's stop or restart, 2026-12-11: "both should clear
\* everything"); told: the delivery notes their senders were given for them (Hub::dropMail). Never one without the other
\* (DroppedTold).
vars == <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out, steered,
          psteer, htimer, gone, told>>

\* The messages waiting in each session of `f`, summed over T.
RECURSIVE Sum(_, _)
Sum(f, T) == IF T = {} THEN 0 ELSE LET x == CHOOSE x \in T: TRUE IN f[x] + Sum(f, T \ {x})

\* The session the window's ensure leaves when every tab is closed (any one: the model has no ids).
Fresh == CHOOSE s \in S: TRUE

\* How many sessions hold another AI's message written into their turn, not yet taken in.
Steered == Cardinality({s \in S: steered[s]})


TypeOK ==
    /\ turn \in [S -> {"none", "open", "stopping"}]
    /\ agents \in [S -> BOOLEAN] /\ wake \in [S -> BOOLEAN]
    /\ cur \in [S -> BOOLEAN] /\ old \in [S -> BOOLEAN] /\ job \in [S -> {"running", "exited", "killed"}]
    /\ stopped \in [S -> BOOLEAN] /\ stopAllAsked \in BOOLEAN
    /\ queue \in [S -> BOOLEAN] /\ blank \in BOOLEAN
    /\ mail \in [S -> 0..MaxMail] /\ pending \in 0..MaxMail
    /\ stoppedAI \in BOOLEAN /\ out \in BOOLEAN /\ steered \in [S -> BOOLEAN] /\ psteer \in [S -> BOOLEAN]
    /\ htimer \in [S -> BOOLEAN]
    /\ gone \in 0..MaxMail /\ told \in 0..MaxMail

Init ==
    /\ turn = [s \in S |-> "none"] /\ agents = [s \in S |-> FALSE] /\ wake = [s \in S |-> FALSE]
    /\ cur = [s \in S |-> FALSE] /\ old = [s \in S |-> FALSE] /\ stopped = [s \in S |-> FALSE]
    /\ job = [s \in S |-> "running"]
    /\ stopAllAsked = FALSE
    /\ queue = [s \in S |-> FALSE] /\ blank = FALSE
    /\ mail = [s \in S |-> 0] /\ pending = 0
    /\ stoppedAI = FALSE /\ out = FALSE /\ steered = [s \in S |-> FALSE] /\ psteer = [s \in S |-> FALSE]
    /\ htimer = [s \in S |-> FALSE]
    /\ gone = 0 /\ told = 0

\* Work that runs in session s: its turn (open, or being stopped), its sub-agents or background programs. Always shown.
LiveRun(s) == turn[s] # "none" \/ agents[s]

\* Work only pending: a self-wake, a declaration of the current conversation. It is no running work.
Pending(s) == wake[s] \/ cur[s]

\* The one rule (sync::opensByItself): something other than the person opens a turn only while the AI is not stopped.
OpensByItself == ~stoppedAI

\* The one rule's other half (sync::pendingShowsWork): what is only pending shows the AI at work only while it may open
\* a turn by itself and the account is not out of credits.
PendingShows == OpensByItself /\ ~out

\* Live work in session s, which the cursor must show.
Live(s) == LiveRun(s) \/ (PendingShows /\ Pending(s))

\* The cursor the server shows: blue (Busy or Working) or grey (Idle). Each fault shows what is pending past one gate.
Blue(s) ==
    \/ LiveRun(s)
    \/ Pending(s) /\ (IF Fault = "declHoldsBlue" THEN ~out
                      ELSE IF Fault = "outShowsWorking" THEN OpensByItself
                      ELSE PendingShows)
    \/ Fault = "oldHoldsBlue" /\ old[s]

\* The person's prompt opens a turn; the person acting ends the blank slate.
Prompt(s) ==
    /\ turn[s] = "none"
    /\ turn' = [turn EXCEPT ![s] = "open"]
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ stopAllAsked' = FALSE
    /\ blank' = FALSE
    /\ stoppedAI' = FALSE
    /\ UNCHANGED <<agents, wake, cur, old, queue, out>>

\* The person queues a prompt while a turn runs (or is being stopped): it opens the next turn once that one is done.
\* The person acting, as a prompt is.
Queue(s) ==
    /\ turn[s] # "none" /\ ~queue[s]
    /\ queue' = [queue EXCEPT ![s] = TRUE]
    /\ blank' = FALSE
    /\ stopAllAsked' = FALSE
    /\ stoppedAI' = FALSE
    /\ UNCHANGED <<turn, agents, wake, cur, old, stopped, out>>

Spawn(s) ==
    /\ turn[s] = "open" /\ ~agents[s]
    /\ agents' = [agents EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<turn, wake, cur, old, stopped, stopAllAsked, queue, blank, psteer>>

Declare(s) ==
    /\ turn[s] = "open" /\ ~cur[s] /\ ~old[s]
    /\ cur' = [cur EXCEPT ![s] = TRUE]
    /\ job' = [job EXCEPT ![s] = "running"]
    /\ UNCHANGED <<turn, agents, wake, old, stopped, stopAllAsked, queue, blank>>

\* The declared job ends on its machine: by itself (exited), or its wrapper killed before it wrote an exit code.
JobEnds(s) ==
    /\ (cur[s] \/ old[s]) /\ job[s] = "running"
    /\ job' \in [S -> {"running", "exited", "killed"}] /\ job'[s] \in {"exited", "killed"}
    /\ \A t \in S \ {s}: job'[t] = job[t]
    /\ UNCHANGED <<turn, agents, wake, cur, old, stopped, stopAllAsked, queue, blank>>

\* What a wait of no seconds reads as ended (JOB_SCRIPT, job_reply): exited, and a wrapper gone with no exit.
Ended(j) == j = "exited" \/ (j = "killed" /\ Fault # "killedRunning")

\* The driver's sweep: a declaration whose job has ended is released, whichever conversation it was made in.
Sweep(s) ==
    /\ Fault # "noSweep"
    /\ (cur[s] \/ old[s]) /\ Ended(job[s])
    /\ cur' = [cur EXCEPT ![s] = FALSE]
    /\ old' = [old EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, agents, wake, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out, steered,
                   psteer, htimer, gone, told>>

\* Only the AI's release takes a declaration off the ledger (docs/coming-back.md), besides the blank slate.
Release(s) ==
    /\ turn[s] = "open"
    /\ \/ cur[s] /\ cur' = [cur EXCEPT ![s] = FALSE] /\ UNCHANGED old
       \/ old[s] /\ old' = [old EXCEPT ![s] = FALSE] /\ UNCHANGED cur
    /\ UNCHANGED <<turn, agents, wake, stopped, stopAllAsked, queue, blank, psteer>>

SetWake(s) ==
    /\ turn[s] = "open" /\ ~wake[s]
    /\ wake' = [wake EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<turn, agents, cur, old, stopped, stopAllAsked, queue, blank, psteer>>

\* What the turn's end gives back (Supervisor::giveBack): another AI's message written into the turn and never taken in
\* waits again, held while the AI is stopped (it goes behind the person's own words, which alone may open the next
\* turn: the person's queue here).
GiveBack(s) ==
    /\ mail' = [mail EXCEPT ![s] = mail[s] + (IF steered[s] THEN 1 ELSE 0)]
    /\ steered' = [steered EXCEPT ![s] = FALSE]

\* A turn's end: a prompt queued for the next turn, or the person's words written into it and never taken in (given
\* back), opens it at once (Supervisor::take, giveBack), else none is open.
Finish(s) ==
    /\ turn[s] = "open"
    /\ turn' = [turn EXCEPT ![s] = IF queue[s] \/ psteer[s] THEN "open" ELSE "none"]
    /\ queue' = [queue EXCEPT ![s] = FALSE]
    /\ psteer' = [psteer EXCEPT ![s] = FALSE]
    /\ GiveBack(s)
    /\ UNCHANGED <<agents, wake, cur, old, stopped, stopAllAsked, blank, pending, htimer>>

AgentEnds(s) ==
    /\ agents[s]
    /\ agents' = [agents EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, wake, cur, old, stopped, stopAllAsked, queue, blank, psteer>>

\* A self-wake comes back as a turn, by itself: what the blank slate cancels.
WakeFires(s) ==
    /\ wake[s] /\ turn[s] = "none"
    /\ OpensByItself \/ Fault = "selfWakeFires"
    /\ turn' = [turn EXCEPT ![s] = "open"]
    /\ wake' = [wake EXCEPT ![s] = FALSE]
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ stopAllAsked' = FALSE
    /\ UNCHANGED <<agents, cur, old, queue, blank, stoppedAI>>

\* The stop of session s's work (Supervisor::blankSlate's stop): an open turn is stopped (its done, or the stop's deadline, ends
\* it, StopDone); with no turn open, sub-agents or harness work outliving the last turn are ended; with nothing
\* running it changes nothing, and the AI is stopped.
StopOne(s) ==
    IF turn[s] = "open" THEN
        /\ turn' = [turn EXCEPT ![s] = "stopping"]
        /\ UNCHANGED <<agents, stopped>>
    ELSE IF turn[s] = "stopping" THEN UNCHANGED <<turn, agents, stopped>>
    ELSE /\ agents' = [agents EXCEPT ![s] = FALSE]
         /\ stopped' = [stopped EXCEPT ![s] = TRUE]
         /\ UNCHANGED turn

\* The driver's done for the stopped turn: the harness, its tool commands and its sub-agents ended (TurnStop.tla). A
\* prompt queued, or the person's words given back, opens the next turn at once: the stop dropped both, so only one
\* the person queued after it (their acting again), or a planted fault, does.
StopDone(s) ==
    /\ turn[s] = "stopping"
    /\ LET peerOpens == Fault = "peerGivenBackOpens" /\ steered[s] /\ ~queue[s]
           opens == queue[s] \/ psteer[s] \/ peerOpens
       IN /\ turn' = [turn EXCEPT ![s] = IF opens THEN "open" ELSE "none"]
          /\ stopped' = [stopped EXCEPT ![s] = ~opens]
          \* The faulty one: another AI's message given back opens the next turn (given in it) while stopped.
          \* Else what was written into the stopped turn and never taken in is dropped, as the blank slate drops what
          \* waits (Supervisor::giveBack under blankTurn_), its sender told (Hub::dropMail): nothing is given back.
          /\ IF peerOpens
             THEN /\ steered' = [steered EXCEPT ![s] = FALSE] /\ pending' = pending - 1 /\ UNCHANGED <<mail, gone, told>>
             ELSE LET d == IF steered[s] THEN 1 ELSE 0 IN
                  /\ steered' = [steered EXCEPT ![s] = FALSE] /\ pending' = pending - d /\ UNCHANGED mail
                  /\ gone' = gone + d /\ told' = IF Fault = "dropsSilently" THEN told ELSE told + d
    /\ queue' = [queue EXCEPT ![s] = FALSE]
    /\ psteer' = [psteer EXCEPT ![s] = FALSE]
    /\ agents' = [agents EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<wake, cur, old, job, stopAllAsked, blank, stoppedAI, out, htimer>>

\* The blank slate's own part, one server action for every caller (Hub::blankSlate): the AI's queued prompts and the
\* person's words written into its turns dropped, its self-wakes cancelled, its declarations dropped, of every
\* session. Each fault keeps one of them.
\* Other AIs' messages waiting for its sessions are dropped too (the owner, 2026-12-11: "both should clear everything",
\* with the check "a queued prompt AND a queued bus message are both gone after /restart"), each sender told (Hub::dropMail),
\* never silently; with `ds` (its sessions closed: CloseEvery), those written into their turns and never taken in too.
\* "blankLosesMail" drops them uncounted (lost); "dropsSilently" drops them and tells no sender.
BlankSlateKeeping(kq, st, ds) ==
    /\ LET d == Sum(mail, S) + (IF ds THEN Steered ELSE 0) IN
       /\ mail' = [s \in S |-> 0]
       /\ steered' = IF ds THEN [s \in S |-> FALSE] ELSE steered
       /\ pending' = IF Fault = "blankLosesMail" THEN pending ELSE pending - d
       /\ gone' = IF Fault = "blankLosesMail" THEN gone ELSE gone + d
       /\ told' = IF Fault \in {"blankLosesMail", "dropsSilently"} THEN told ELSE told + d
    /\ queue' = IF Fault = "blankKeepsQueue" \/ kq THEN queue ELSE [s \in S |-> FALSE]
    /\ psteer' = IF Fault = "blankKeepsSteer" THEN psteer ELSE [s \in S |-> FALSE]
    \* The harness's process ended at its first idle point (Supervisor::retire), and its own timers with it.
    /\ htimer' = IF Fault = "blankKeepsHarnessTimer" THEN htimer ELSE [s \in S |-> FALSE]
    \* "selfWakeFires" and "declHoldsBlue" keep theirs too, as the plain stop did before 2026-12-10: else nothing is left
    \* for their bug to fire or to show.
    /\ wake' = IF Fault \in {"blankKeepsWake", "selfWakeFires"} THEN wake ELSE [s \in S |-> FALSE]
    /\ cur' = IF Fault \in {"blankKeepsOwn", "declHoldsBlue"} THEN cur ELSE [s \in S |-> FALSE]
    /\ old' = IF Fault \in {"blankKeepsOwn", "declHoldsBlue"} THEN old ELSE [s \in S |-> FALSE]
    /\ blank' = st
    /\ stoppedAI' = st
BlankSlate == BlankSlateKeeping(FALSE, TRUE, FALSE)

StopEveryKeeping(shown, kq, st) ==
    /\ LET Stopping == IF Fault = "stopAllShownOnly" THEN {shown} ELSE S
           Next1(s) == IF turn[s] = "open" THEN "stopping" ELSE turn[s]
           Ends(s) == s \in Stopping /\ turn[s] = "none" /\ Fault # "blankKeepsAgents"
       IN /\ turn' = [s \in S |-> IF s \in Stopping THEN Next1(s) ELSE turn[s]]
          /\ agents' = [s \in S |-> IF Ends(s) THEN FALSE ELSE agents[s]]
          /\ stopped' = [s \in S |-> IF s \in Stopping /\ turn[s] = "none" THEN TRUE ELSE stopped[s]]
    /\ stopAllAsked' = TRUE
    /\ BlankSlateKeeping(kq, st, FALSE)
StopEvery(shown) == StopEveryKeeping(shown, FALSE, TRUE)

\* The person's stop, from the tab showing `shown` (Command-Escape, /stop, /stop all; Glenn, 2026-12-10: "its a blank
\* slate. tabula rasa."): a stop of every live session of the AI, in one press, and the blank slate. The faulty one
\* ("stopAllShownOnly") stops the shown session only; "plainStopKeepsQueue" is the plain stop before 2026-12-10.
Stop(shown) ==
    IF Fault = "plainStopKeepsQueue"
    THEN /\ StopOne(shown)
         /\ stoppedAI' = TRUE
         /\ UNCHANGED <<queue, wake, cur, old, stopAllAsked, blank, psteer, htimer, mail, pending, steered, gone, told>>
    ELSE StopEvery(shown)

\* The person closed every session tab of the AI (Command-W or /close on each, the last one leaving the AI none
\* open): each archive ended its session's driver, and with it the turn and the sub-agents; then the blank slate,
\* which carries another AI's waiting messages to the session that remains, held there until the person prompts (the AI
\* is stopped). The faulty one leaves them archived.
CloseEvery ==
    /\ turn' = [s \in S |-> "none"]
    /\ agents' = [s \in S |-> FALSE]
    /\ stopped' = [s \in S |-> TRUE]
    /\ stopAllAsked' = TRUE
    /\ BlankSlateKeeping(FALSE, TRUE, TRUE)

\* The conversation started fresh (/clear): its driver is ended (Supervisor::resetContext), and with it the turn, the
\* sub-agents and the queue; its declarations stay on the ledger, of a conversation the person left.
Clear(s) ==
    /\ ~steered[s]     \* what /clear discards of a turn is TurnStop.tla's (DeliveredOnce), not modelled here
    /\ turn' = [turn EXCEPT ![s] = "none"]
    /\ agents' = [agents EXCEPT ![s] = FALSE]
    /\ old' = [old EXCEPT ![s] = old[s] \/ cur[s]]
    /\ cur' = [cur EXCEPT ![s] = FALSE]
    /\ stopped' = [stopped EXCEPT ![s] = TRUE]
    /\ queue' = [queue EXCEPT ![s] = FALSE]
    /\ psteer' = [psteer EXCEPT ![s] = FALSE]
    /\ htimer' = [htimer EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<wake, stopAllAsked, blank>>

\* Another AI's message: it waits for the session's next turn (the AI available), or, while the AI is stopped, is held
\* (Hub::holdReason; its sender told so).
MailSent(s) ==
    /\ pending + gone < MaxMail
    /\ mail' = [mail EXCEPT ![s] = mail[s] + 1]
    /\ pending' = pending + 1
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, stoppedAI, out, steered>>
    /\ UNCHANGED <<psteer, htimer>>

\* What waits opens the session's next turn and is given: never while the AI is stopped.
MailOpens(s) ==
    /\ turn[s] = "none" /\ mail[s] > 0
    /\ OpensByItself \/ Fault = "peerOpens"
    /\ turn' = [turn EXCEPT ![s] = "open"]
    /\ mail' = [mail EXCEPT ![s] = 0]
    /\ pending' = pending - mail[s]
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ stopAllAsked' = FALSE
    /\ blank' = FALSE
    /\ UNCHANGED <<agents, wake, cur, old, job, queue, stoppedAI, out, steered>>
    /\ UNCHANGED <<psteer, htimer, gone, told>>

\* What waits is given into a turn that runs (or the one after it): once the person's prompt has ended the stop.
MailGiven(s) ==
    /\ turn[s] = "open" /\ mail[s] > 0 /\ OpensByItself
    /\ mail' = [mail EXCEPT ![s] = 0]
    /\ pending' = pending - mail[s]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, stoppedAI, out, steered>>
    /\ UNCHANGED <<psteer, htimer, gone, told>>

\* Another AI's message written into the turn that runs (Supervisor::bus, steered): not yet taken in.
MailSteer(s) ==
    /\ turn[s] = "open" /\ mail[s] > 0 /\ ~steered[s] /\ OpensByItself
    /\ mail' = [mail EXCEPT ![s] = mail[s] - 1]
    /\ steered' = [steered EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, pending, stoppedAI, out>>
    /\ UNCHANGED <<psteer, htimer>>

\* The harness takes it in at a tool boundary: given.
TakeIn(s) ==
    /\ steered[s] /\ turn[s] = "open"
    /\ steered' = [steered EXCEPT ![s] = FALSE]
    /\ pending' = pending - 1
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, stoppedAI, out>>
    /\ UNCHANGED <<psteer, htimer>>

\* The person writes into the turn that runs (Supervisor::steer): their words, not yet taken in. The person acting, as a
\* prompt is.
PersonSteer(s) ==
    /\ turn[s] = "open" /\ ~psteer[s]
    /\ psteer' = [psteer EXCEPT ![s] = TRUE]
    /\ blank' = FALSE
    /\ stopAllAsked' = FALSE
    /\ stoppedAI' = FALSE
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, queue, mail, pending, out, steered>>

\* The harness takes the person's words in at a tool boundary.
PersonTakeIn(s) ==
    /\ psteer[s] /\ turn[s] = "open"
    /\ psteer' = [psteer EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out,
                   steered>>

\* The AI sets a timer or task in its harness's own process (CronCreate, a /loop wakeup) during a turn. Only where the
\* cfg says HarnessTimers (StopGrey.cfg and its witness): the liveness and mail cfgs, which check the rest, stay in the
\* 60 s cap without it.
SetHarnessTimer(s) ==
    /\ HarnessTimers /\ turn[s] = "open" /\ ~htimer[s]
    /\ htimer' = [htimer EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out,
                   steered, psteer>>

\* It fires: the harness begins a turn of its own, which nexus's hold does not reach (the harness does not know it).
HarnessFires(s) ==
    /\ htimer[s] /\ turn[s] = "none"
    /\ turn' = [turn EXCEPT ![s] = "open"]
    /\ htimer' = [htimer EXCEPT ![s] = FALSE]
    /\ stopped' = [stopped EXCEPT ![s] = FALSE]
    /\ stopAllAsked' = FALSE
    /\ UNCHANGED <<agents, wake, cur, old, job, queue, blank, mail, pending, stoppedAI, out, steered, psteer>>

\* The person's restart of the AI (/restart; or `nexus-server restart-ai`, p FALSE; Hub::applyMessage, Drivers::restartAI,
\* Supervisor::restart; the owner, 2026-12-11: "both should clear everything", "It's fair to say you should probably
\* implicitly /stop before you restart.", "These are intentionally destructive commands. They mean what they say."): the
\* person's stop itself (StopEvery: every session's work stopped, the blank slate), then a fresh driver in each, which
\* nothing here distinguishes from the old (its harness's own timers end with the old process, as the blank slate's
\* do). Only the stop's mark differs: the person's own restart ends a stop and leaves the AI ready, as their prompt
\* would; a restart the person did not ask for leaves a stop the person made, and else the AI ready too (the
\* coordinator, 2026-12-11). Another AI's message waiting for the AI, and mail nexus held for it, is dropped as the stop
\* drops it, its sender told (DroppedTold); what arrives after it is given as to any AI ready, or held while a stop the
\* person made stands. It is one step: the code takes the stop and the restart in one call, before anything else is
\* applied (Hub::applyMessage then Drivers::restartAsk, review of d61e2697), so nothing the person or another AI sends
\* lands between the two to be dropped by the second. The faults: "restartKeepsQueue" keeps the queue, as the restart of the earlier rounds of 2026-12-11
\* did; "adminRestartReleases" ends the person's stop on another's restart. RestartsOn says whether an instance takes
\* it: StopGrey.cfg and StopGreyLive.cfg leave it out (NoRestartsOn) to keep their 60 s per commit; StopGreyRestart.cfg
\* and StopGreyRestartLive.cfg check it, nightly. No trace binds this module to the code (it has none), so the restart
\* here is held to the code by server_unit_notes (restartMakesABlankSlate, restartEndsThePersonsStop,
\* stopStaysStopped's restart-ai case) and supervisor_unit_person_restart.
RestartsOn == TRUE
NoRestartsOn == FALSE
RestartStays(p) == ~p /\ stoppedAI /\ Fault # "adminRestartReleases"
RestartBy(p) ==
    /\ RestartsOn
    /\ StopEveryKeeping(Fresh, Fault = "restartKeepsQueue", RestartStays(p))
    /\ UNCHANGED <<job, out>>

\* The account runs out of credits, or has them again. Out of credits opens and holds no turn here: it only changes
\* what the pip shows of what is pending (OutOfCredits.tla has the rest).
Credits ==
    /\ out' = ~out
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, steered>>

Next ==
    \/ \E s \in S:
        \/ /\ \/ Prompt(s) \/ Queue(s) \/ WakeFires(s)
           /\ UNCHANGED <<job, mail, pending, out, steered, psteer, htimer, gone, told>>
        \/ Stop(s) /\ UNCHANGED <<job, out>>
        \/ /\ \/ Spawn(s) \/ Release(s) \/ SetWake(s) \/ AgentEnds(s)
           /\ UNCHANGED <<job, mail, pending, out, stoppedAI, steered, htimer, gone, told>>
        \/ Clear(s) /\ UNCHANGED <<job, mail, pending, out, stoppedAI, steered, gone, told>>
        \/ Finish(s) /\ UNCHANGED <<job, out, stoppedAI, gone, told>>
        \/ StopDone(s) /\ UNCHANGED <<job, out, stoppedAI>>
        \/ (Declare(s) \/ JobEnds(s) \/ Sweep(s)) /\ UNCHANGED <<mail, pending, out, stoppedAI, steered, psteer, htimer, gone, told>>
        \/ (MailSent(s) \/ MailOpens(s) \/ MailGiven(s) \/ MailSteer(s) \/ TakeIn(s)) /\ UNCHANGED <<gone, told>>
        \/ (PersonSteer(s) \/ PersonTakeIn(s)) /\ UNCHANGED <<htimer, gone, told>>
        \/ (SetHarnessTimer(s) \/ HarnessFires(s)) /\ UNCHANGED <<gone, told>>
    \/ CloseEvery /\ UNCHANGED <<job, out>>
    \/ Credits /\ UNCHANGED <<psteer, htimer, gone, told>>
    \/ \E p \in BOOLEAN : RestartBy(p)

Spec == Init /\ [][Next]_vars

\* The sweep runs at each turn's start and end and every 10 minutes while any declaration is held; a stopped turn's
\* done comes (or the stop's deadline ends the driver).
FairSpec == Spec /\ \A s \in S: WF_vars(Sweep(s)) /\ WF_vars(StopDone(s))

\* And what waits for a session is given at each chance it has (Hub::deliverHeld, run every pass of the server's loop):
\* strongly fair, since a turn opens and ends around it.
MailFairSpec == FairSpec /\ \A s \in S: SF_vars(MailGiven(s)) /\ SF_vars(MailOpens(s))

\* After the person's stop completes, no turn is live in the session until something opens one again.
StopEndsTurn == \A s \in S: stopped[s] => turn[s] = "none"

\* After the person's stop completes the cursor is grey, unless work is genuinely live: a sub-agent or background
\* program; or, once the person has prompted again, a self-wake pending or a declaration of the current conversation.
StopMeansGrey == \A s \in S: stopped[s] /\ ~Live(s) => ~Blue(s)

\* Grey only when nothing is live (GreyCursor.tla GreyMeansStopped, for this module's work).
GreyMeansStopped == \A s \in S: ~Blue(s) => ~Live(s)

\* /stop all leaves no session of the AI with an open turn that is not being stopped, until a turn opens again.
StopAllEndsEvery == stopAllAsked => \A s \in S: turn[s] # "open"

\* The blank slate, until the person acts again: no queued prompt, none of the person's words left to give back, no
\* self-wake, no declaration, no turn open (nothing re-armed one by itself), and each session whose stopped turn is done
\* has no sub-agent and a grey pip. Every stop of the person's is the blank slate (Glenn, 2026-12-10: "stop clears
\* queued prompts"), so this is also what StopKeepsQueue was, turned around.
BlankSlateEmpty ==
    blank => \A s \in S:
        /\ ~queue[s] /\ ~psteer[s] /\ ~htimer[s] /\ ~wake[s] /\ ~cur[s] /\ ~old[s]
        /\ turn[s] # "open"
        /\ turn[s] = "none" => (~agents[s] /\ ~Blue(s))

\* Another AI's message is never lost: every one sent and not yet given waits (or is held) in a session that is open.
MailKept == pending = Sum(mail, S) + Steered

\* Never silently: every other AI's message the blank slate dropped (the person's stop or restart) was told to its
\* sender (Hub::dropMail). "dropsSilently" drops without telling (witness WStopGreyDropsSilently).
DroppedTold == told = gone

\* Stay stopped: while the AI is stopped no turn opens but by the person's prompt, which ends the stop. Their queue, typed
\* before it, no longer opens one (Glenn, 2026-12-10: "stop clears queued prompts", which supersedes "or their own
\* queue, typed before it, taken once the stopped turn is done").
NoTurnWhileStopped ==
    [][\A s \in S: (stoppedAI /\ turn[s] # "open" /\ turn'[s] = "open") => ~stoppedAI']_vars

\* Grey iff nothing runs, while the AI is stopped or out of credits (re-d52e8105, re-5627d95c): a held wake, message or
\* declaration shows nothing; a turn, a sub-agent or a background program that runs shows blue.
StoppedGreyIffNotLive == \A s \in S: (stoppedAI \/ out) => (Blue(s) <=> LiveRun(s))

\* The blank slate is a stop.
BlankIsStopped == blank => stoppedAI

\* What who says of the AI: stopped while the person's stop holds, whatever runs; else working while work runs, else
\* idle. With "whoIdle", the stop is not read.
WhoState == IF stoppedAI /\ Fault # "whoIdle" THEN "stopped"
            ELSE IF \E s \in S: LiveRun(s) THEN "working" ELSE "idle"

\* Who reads stopped exactly while the AI is stopped: never idle, never working.
WhoSaysStopped == (WhoState = "stopped") <=> stoppedAI

\* The stop's start and its end each change what who reads, into stopped and out of it: what the friend note stopped tells.
ToldOfStop ==
    [][(stoppedAI' # stoppedAI) => (WhoState' # WhoState /\ (WhoState' = "stopped" \/ WhoState = "stopped"))]_vars

\* Held mail goes: once the person's prompt has ended the stop, a message waiting in a session is given.
HeldMailGiven == \A s \in S: (mail[s] > 0 /\ ~stoppedAI) ~> (mail[s] = 0 \/ stoppedAI)

\* And the pip goes grey: every stopped turn's done comes, and nothing is left blue.
BlankSlateGoesGrey == blank ~> (~blank \/ \A s \in S: turn[s] = "none" /\ ~Blue(s))

\* No stop path but the blank slate takes a declaration off the ledger: only the AI's release does, the sweep of a job
\* that ended, or the blank slate the person asked for.
KeptOnLedger ==
    [][\A s \in S: ~((\E t \in S: Release(t) \/ Sweep(t) \/ Stop(t)) \/ CloseEvery \/ \E p \in BOOLEAN : RestartBy(p))
                    => ((cur[s] \/ old[s]) => (cur'[s] \/ old'[s]))]_vars

\* A declaration whose job has ended (exited, or its wrapper killed) is released, the AI's wait or not.
FinishedReleased == \A s \in S: ((cur[s] \/ old[s]) /\ job[s] # "running") ~> ~(cur[s] \/ old[s])

\* A restart leaves the person's stop's blank slate: nothing queued, none of the person's words to give back, no harness
\* timer, no self-wake, no declaration, no turn open (each open one is being stopped).
RestartLeavesBlankSlate ==
    [][(\E p \in BOOLEAN : RestartBy(p)) =>
         \A s \in S: ~queue'[s] /\ ~psteer'[s] /\ ~htimer'[s] /\ ~wake'[s] /\ ~cur'[s] /\ ~old'[s] /\ turn'[s] # "open"]_vars
\* Only the person's own act ends a stop: a restart the person did not ask for leaves the AI stopped if they stopped it
\* ("stay stopped."); the person's own restart leaves it ready.
RestartAiKeepsTheStop == [][RestartBy(FALSE) /\ stoppedAI => stoppedAI']_vars
PersonsRestartIsReady == [][RestartBy(TRUE) => ~stoppedAI']_vars
=============================================================================
