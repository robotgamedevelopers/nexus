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
(*   "unknownHeld"      a job its machine has no record of held, and      *)
(*                      asked again every sweep, for ever (Stella's 18    *)
(*                      jobs on intel and vision, 2026-12-18: run as one  *)
(*                      login, asked as another): FinishedReleased        *)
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
(* Each declaration is of a job (job): running, exited, killed (its      *)
(* wrapper died before it wrote an exit code), or unknown (its machine    *)
(* has no record of it: collected over a day ago, or the AI now reaches   *)
(* the machine as another login than the one it ran as). The sweep        *)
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
(*                                                                         *)
(* Waiting on a reply (Glenn, 2026-12-12: "When you are waiting for her   *)
(* reply, you should not have a grey pip, but a blue one." / "This is a   *)
(* nexus bug."): `await` is a message the session sent another AI with no *)
(* message back from that AI yet (Hub::awaitsReply). It is pending work,  *)
(* as a self-wake is (Pending), shown as the one rule allows. AwaitSent    *)
(* is a send in a turn; AwaitEnds the peer's message, the peer stopped,   *)
(* down, off duty or idle since the message, or the hour's bound          *)
(* (Hub::kAwaitReplyMs), all one step here, the peer not modelled; Clear  *)
(* ends it (a wait from before the conversation began holds it no more,   *)
(* conversationStart), and the blank slate drops it (awaiting_.erase).    *)
(* Faults, each with its reversed witness:                                 *)
(*   "awaitGrey"        the server before 2026-12-12: a wait on a reply   *)
(*                      showed nothing, grey as if the AI waited on the   *)
(*                      person: GreyMeansStopped, AwaitShowsBlue          *)
(*   "blankKeepsAwait"  the blank slate kept a wait: BlankSlateEmpty      *)
(*                                                                         *)
(* The peer (Peer, its own cfg StopGreyPeer.cfg; review of #1793): the AI *)
(* the wait is on, one for all sessions. `prun` is what its supervisor    *)
(* runs (Hub::sessionWorking), `pdecl` what it has only pending (a        *)
(* declaration, a wake, its own waits: its pip blue with nothing running),*)
(* `pout` out of credits. `pseen[s]` is the wait having seen the peer run  *)
(* since its message (AwaitedReply::seenRun); `ended[s]` a wait that ended *)
(* and was left in the server's map. A reply may truly come while the peer *)
(* runs, or has not yet run since the message and is not out of credits   *)
(* (AwaitLive); the server holds the wait while Hub::replyMayCome says so *)
(* (AwaitHeld), and erases it the first time it says no (AwaitObserved).  *)
(* The model sees every run of the peer; the server, each pass's.          *)
(* Faults of the peer, each with its reversed witness, all                *)
(* AwaitHeldOnlyIfLive:                                                   *)
(*   "awaitComesBack"   an ended wait not erased, recomputed each pass,   *)
(*                      so the peer at work again brought it back          *)
(*   "awaitByPeerPip"   the peer judged by its shown pip: its declaration  *)
(*                      (or a cycle of waits) held the sender blue         *)
(*   "awaitOutOfCredits" a peer out of credits read as one that may reply *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS S, Fault, MaxMail, HarnessTimers, Peer

ASSUME Fault \in {"none", "oldHoldsBlue", "stopAllShownOnly", "noSweep", "killedRunning", "unknownHeld",
                  "blankKeepsQueue",
                  "blankKeepsWake", "blankKeepsOwn", "blankKeepsAgents", "blankKeepsSteer", "plainStopKeepsQueue", "blankKeepsHarnessTimer",
                  "blankLosesMail", "selfWakeFires", "peerOpens", "declHoldsBlue", "outShowsWorking",
                  "peerGivenBackOpens", "whoIdle", "awaitGrey", "blankKeepsAwait",
                  "awaitComesBack", "awaitByPeerPip", "awaitOutOfCredits"} /\
       S # {} /\ MaxMail \in Nat /\ HarnessTimers \in BOOLEAN /\ Peer \in BOOLEAN

VARIABLES turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out, steered,
          psteer, htimer, await, prun, pdecl, pout, pseen, ended

peerVars == <<prun, pdecl, pout, pseen, ended>>

vars == <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out, steered,
          psteer, htimer, await, prun, pdecl, pout, pseen, ended>>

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
    /\ cur \in [S -> BOOLEAN] /\ old \in [S -> BOOLEAN] /\ job \in [S -> {"running", "exited", "killed", "unknown"}]
    /\ stopped \in [S -> BOOLEAN] /\ stopAllAsked \in BOOLEAN
    /\ queue \in [S -> BOOLEAN] /\ blank \in BOOLEAN
    /\ mail \in [S -> 0..MaxMail] /\ pending \in 0..MaxMail
    /\ stoppedAI \in BOOLEAN /\ out \in BOOLEAN /\ steered \in [S -> BOOLEAN] /\ psteer \in [S -> BOOLEAN]
    /\ htimer \in [S -> BOOLEAN]
    /\ await \in [S -> BOOLEAN]
    /\ prun \in BOOLEAN /\ pdecl \in BOOLEAN /\ pout \in BOOLEAN
    /\ pseen \in [S -> BOOLEAN] /\ ended \in [S -> BOOLEAN]

Init ==
    /\ turn = [s \in S |-> "none"] /\ agents = [s \in S |-> FALSE] /\ wake = [s \in S |-> FALSE]
    /\ cur = [s \in S |-> FALSE] /\ old = [s \in S |-> FALSE] /\ stopped = [s \in S |-> FALSE]
    /\ job = [s \in S |-> "running"]
    /\ stopAllAsked = FALSE
    /\ queue = [s \in S |-> FALSE] /\ blank = FALSE
    /\ mail = [s \in S |-> 0] /\ pending = 0
    /\ stoppedAI = FALSE /\ out = FALSE /\ steered = [s \in S |-> FALSE] /\ psteer = [s \in S |-> FALSE]
    /\ htimer = [s \in S |-> FALSE]
    /\ await = [s \in S |-> FALSE]
    \* Without Peer, a peer that runs for ever: every wait is live, as before the peer was modelled.
    /\ prun = ~Peer /\ pdecl = FALSE /\ pout = FALSE
    /\ pseen = [s \in S |-> FALSE] /\ ended = [s \in S |-> FALSE]

\* A reply may truly come for session s's wait: the peer runs, or has not run since the message and can.
AwaitLive(s) == await[s] /\ (prun \/ (~pseen[s] /\ ~pout))

\* What the server reads of the peer (Hub::replyMayCome): it runs (by its supervisor; with "awaitByPeerPip", by its
\* shown pip, which what is only pending turns blue), and whether a reply may come.
PeerReadRuns == prun \/ (Fault = "awaitByPeerPip" /\ pdecl)
ReplyMayCome(s) == (PeerReadRuns \/ ~pseen[s]) /\ (PeerReadRuns \/ ~pout \/ Fault = "awaitOutOfCredits")

\* The wait the server holds for session s (Hub::awaitedPeer): its own while a reply may come, and, with
\* "awaitComesBack", an ended one left in the map, recomputed.
AwaitHeld(s) == (await[s] \/ (Fault = "awaitComesBack" /\ ended[s])) /\ ReplyMayCome(s)

\* Work that runs in session s: its turn (open, or being stopped), its sub-agents or background programs. Always shown.
LiveRun(s) == turn[s] # "none" \/ agents[s]

\* Work only pending: a self-wake, a declaration of the current conversation, a wait on another AI's reply. It is no
\* running work.
Pending(s) == wake[s] \/ cur[s] \/ AwaitLive(s)

\* What the server reads as pending: with "awaitGrey", a wait on a reply is not read.
PendingRead(s) == wake[s] \/ cur[s] \/ (AwaitHeld(s) /\ Fault # "awaitGrey")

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
    \/ PendingRead(s) /\ (IF Fault = "declHoldsBlue" THEN ~out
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

\* The declared job ends on its machine: by itself (exited), or its wrapper killed before it wrote an exit code; or
\* the machine, as the AI reaches it now, has no record of it (unknown), whatever it was.
JobEnds(s) ==
    /\ (cur[s] \/ old[s]) /\ job[s] # "unknown"
    /\ job' \in [S -> {"running", "exited", "killed", "unknown"}]
    /\ job'[s] \in IF job[s] = "running" THEN {"exited", "killed", "unknown"} ELSE {"unknown"}
    /\ \A t \in S \ {s}: job'[t] = job[t]
    /\ UNCHANGED <<turn, agents, wake, cur, old, stopped, stopAllAsked, queue, blank>>

\* What a wait of no seconds reads as ended (JOB_SCRIPT, job_reply): exited, and a wrapper gone with no exit.
Ended(j) == j = "exited" \/ (j = "killed" /\ Fault # "killedRunning") \/ (j = "unknown" /\ Fault # "unknownHeld")

\* The driver's sweep: a declaration whose job has ended is released, whichever conversation it was made in.
Sweep(s) ==
    /\ Fault # "noSweep"
    /\ (cur[s] \/ old[s]) /\ Ended(job[s])
    /\ cur' = [cur EXCEPT ![s] = FALSE]
    /\ old' = [old EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, agents, wake, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out, steered,
                   psteer, htimer, await>>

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
    /\ UNCHANGED <<agents, wake, cur, old, stopped, stopAllAsked, blank, pending, htimer, await>>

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
          /\ IF peerOpens
             THEN /\ steered' = [steered EXCEPT ![s] = FALSE] /\ pending' = pending - 1 /\ UNCHANGED mail
             ELSE GiveBack(s) /\ UNCHANGED pending
    /\ queue' = [queue EXCEPT ![s] = FALSE]
    /\ psteer' = [psteer EXCEPT ![s] = FALSE]
    /\ agents' = [agents EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<wake, cur, old, job, stopAllAsked, blank, stoppedAI, out, htimer, await>>

\* The blank slate's own part, one server action for every caller (Hub::blankSlate): the AI's queued prompts and the
\* person's words written into its turns dropped, its self-wakes cancelled, its declarations dropped, of every
\* session. Each fault keeps one of them.
BlankSlate ==
    /\ queue' = IF Fault = "blankKeepsQueue" THEN queue ELSE [s \in S |-> FALSE]
    /\ psteer' = IF Fault = "blankKeepsSteer" THEN psteer ELSE [s \in S |-> FALSE]
    \* The harness's process ended at its first idle point (Supervisor::retire), and its own timers with it.
    /\ htimer' = IF Fault = "blankKeepsHarnessTimer" THEN htimer ELSE [s \in S |-> FALSE]
    \* "selfWakeFires" and "declHoldsBlue" keep theirs too, as the plain stop did before 2026-12-10: else nothing is left
    \* for their bug to fire or to show.
    /\ wake' = IF Fault \in {"blankKeepsWake", "selfWakeFires"} THEN wake ELSE [s \in S |-> FALSE]
    /\ cur' = IF Fault \in {"blankKeepsOwn", "declHoldsBlue"} THEN cur ELSE [s \in S |-> FALSE]
    /\ old' = IF Fault \in {"blankKeepsOwn", "declHoldsBlue"} THEN old ELSE [s \in S |-> FALSE]
    \* Its waits on replies (Hub::blankSlate, awaiting_.erase).
    /\ await' = IF Fault = "blankKeepsAwait" THEN await ELSE [s \in S |-> FALSE]
    /\ blank' = TRUE
    /\ stoppedAI' = TRUE

StopEvery(shown) ==
    /\ LET Stopping == IF Fault = "stopAllShownOnly" THEN {shown} ELSE S
           Next1(s) == IF turn[s] = "open" THEN "stopping" ELSE turn[s]
           Ends(s) == s \in Stopping /\ turn[s] = "none" /\ Fault # "blankKeepsAgents"
       IN /\ turn' = [s \in S |-> IF s \in Stopping THEN Next1(s) ELSE turn[s]]
          /\ agents' = [s \in S |-> IF Ends(s) THEN FALSE ELSE agents[s]]
          /\ stopped' = [s \in S |-> IF s \in Stopping /\ turn[s] = "none" THEN TRUE ELSE stopped[s]]
    /\ stopAllAsked' = TRUE
    /\ BlankSlate

\* The person's stop, from the tab showing `shown` (Command-Escape, /stop, /stop all; Glenn, 2026-12-10: "its a blank
\* slate. tabula rasa."): a stop of every live session of the AI, in one press, and the blank slate. The faulty one
\* ("stopAllShownOnly") stops the shown session only; "plainStopKeepsQueue" is the plain stop before 2026-12-10.
Stop(shown) ==
    IF Fault = "plainStopKeepsQueue"
    THEN /\ StopOne(shown)
         /\ stoppedAI' = TRUE
         /\ UNCHANGED <<queue, wake, cur, old, stopAllAsked, blank, psteer, htimer, await>>
    ELSE StopEvery(shown)

\* The person closed every session tab of the AI (Command-W or /close on each, the last one leaving the AI none
\* open): each archive ended its session's driver, and with it the turn and the sub-agents; then the blank slate,
\* which carries another AI's waiting messages to the session that remains, held there until the person prompts (the AI
\* is stopped). The faulty one leaves them archived.
CloseEvery ==
    /\ mail' = IF Fault = "blankLosesMail" THEN [s \in S |-> 0]
               ELSE [s \in S |-> IF s = Fresh THEN Sum(mail, S) + Steered ELSE 0]
    /\ steered' = [s \in S |-> FALSE]
    /\ UNCHANGED pending
    /\ turn' = [s \in S |-> "none"]
    /\ agents' = [s \in S |-> FALSE]
    /\ stopped' = [s \in S |-> TRUE]
    /\ stopAllAsked' = TRUE
    /\ BlankSlate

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
    /\ await' = [await EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<wake, stopAllAsked, blank>>

\* Another AI's message: it waits for the session's next turn (the AI available), or, while the AI is stopped, is held
\* (Hub::holdReason; its sender told so).
MailSent(s) ==
    /\ pending < MaxMail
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
    /\ UNCHANGED <<psteer, htimer, await>>

\* What waits is given into a turn that runs (or the one after it): once the person's prompt has ended the stop.
MailGiven(s) ==
    /\ turn[s] = "open" /\ mail[s] > 0 /\ OpensByItself
    /\ mail' = [mail EXCEPT ![s] = 0]
    /\ pending' = pending - mail[s]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, stoppedAI, out, steered>>
    /\ UNCHANGED <<psteer, htimer, await>>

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

\* The account runs out of credits, or has them again. Out of credits opens and holds no turn here: it only changes
\* what the pip shows of what is pending (OutOfCredits.tla has the rest).
Credits ==
    /\ out' = ~out
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, steered>>

\* The AI sends another AI a message in a turn of session s (Hub::sendBus): it waits on that AI's reply.
AwaitSent(s) ==
    /\ turn[s] = "open" /\ ~await[s]
    /\ await' = [await EXCEPT ![s] = TRUE]
    \* A new message: the peer is yet to take it (a new AwaitedReply over any old one).
    /\ pseen' = [pseen EXCEPT ![s] = FALSE]
    /\ ended' = [ended EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out,
                   steered, psteer, htimer, prun, pdecl, pout>>

\* The wait ends without the person: the peer's message (sendBus), the peer stopped, down, off duty or idle since the
\* message (Hub::replyMayCome), or an hour gone (Hub::kAwaitReplyMs).
AwaitEnds(s) ==
    /\ await[s]
    /\ await' = [await EXCEPT ![s] = FALSE]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out,
                   steered, psteer, htimer, peerVars>>

\* The server looks at a wait no reply can end any more (Hub::awaitedPeer): erased; with "awaitComesBack", left in its
\* map (ended).
AwaitObserved(s) ==
    /\ await[s] /\ ~ReplyMayCome(s)
    /\ await' = [await EXCEPT ![s] = FALSE]
    /\ ended' = [ended EXCEPT ![s] = Fault = "awaitComesBack"]
    /\ UNCHANGED <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out,
                   steered, psteer, htimer, prun, pdecl, pout, pseen>>

OtherVars == <<turn, agents, wake, cur, old, job, stopped, stopAllAsked, queue, blank, mail, pending, stoppedAI, out,
               steered, psteer, htimer, await>>

\* The peer starts to run (a turn, its children), seen by every wait on it; or comes to rest.
PeerRuns ==
    /\ Peer /\ ~prun /\ ~pout
    /\ prun' = TRUE
    /\ pseen' = [s \in S |-> pseen[s] \/ await[s]]
    /\ UNCHANGED <<pdecl, pout, ended>> /\ UNCHANGED OtherVars
PeerRests ==
    /\ Peer /\ prun
    /\ prun' = FALSE
    /\ UNCHANGED <<pdecl, pout, pseen, ended>> /\ UNCHANGED OtherVars
\* What it has only pending (a declaration, a wake, its own wait) comes or goes; it runs out of credits, or has them.
PeerPends ==
    /\ Peer /\ pdecl' = ~pdecl
    /\ UNCHANGED <<prun, pout, pseen, ended>> /\ UNCHANGED OtherVars
PeerCredits ==
    /\ Peer /\ ~prun /\ pout' = ~pout
    /\ UNCHANGED <<prun, pdecl, pseen, ended>> /\ UNCHANGED OtherVars

OldNext ==
    \/ \E s \in S:
        \/ /\ \/ Prompt(s) \/ Queue(s) \/ WakeFires(s)
           /\ UNCHANGED <<job, mail, pending, out, steered, psteer, htimer, await>>
        \/ Stop(s) /\ UNCHANGED <<job, mail, pending, out, steered>>
        \/ /\ \/ Spawn(s) \/ Release(s) \/ SetWake(s) \/ AgentEnds(s)
           /\ UNCHANGED <<job, mail, pending, out, stoppedAI, steered, htimer, await>>
        \/ Clear(s) /\ UNCHANGED <<job, mail, pending, out, stoppedAI, steered>>
        \/ /\ \/ Finish(s) \/ StopDone(s)
           /\ UNCHANGED <<job, out, stoppedAI>>
        \/ (Declare(s) \/ JobEnds(s) \/ Sweep(s)) /\ UNCHANGED <<mail, pending, out, stoppedAI, steered, psteer, htimer, await>>
        \/ (MailSent(s) \/ MailSteer(s) \/ TakeIn(s)) /\ UNCHANGED await
        \/ MailOpens(s) \/ MailGiven(s)
        \/ (PersonSteer(s) \/ PersonTakeIn(s)) /\ UNCHANGED <<htimer, await>>
        \/ (SetHarnessTimer(s) \/ HarnessFires(s)) /\ UNCHANGED await
    \/ CloseEvery /\ UNCHANGED <<job, out>>
    \/ Credits /\ UNCHANGED <<psteer, htimer, await>>

Next ==
    \/ OldNext /\ UNCHANGED peerVars
    \/ \E s \in S: AwaitSent(s) \/ AwaitEnds(s) \/ AwaitObserved(s)
    \/ PeerRuns \/ PeerRests \/ PeerPends \/ PeerCredits

Spec == Init /\ [][Next]_vars

\* The sweep runs at each turn's start and end and every 10 minutes while any declaration is held; a stopped turn's
\* done comes (or the stop's deadline ends the driver).
FairSpec == Spec /\ \A s \in S: WF_vars(Sweep(s) /\ UNCHANGED peerVars) /\ WF_vars(StopDone(s) /\ UNCHANGED peerVars)

\* And what waits for a session is given at each chance it has (Hub::deliverHeld, run every pass of the server's loop):
\* strongly fair, since a turn opens and ends around it.
MailFairSpec == FairSpec /\ \A s \in S: SF_vars(MailGiven(s) /\ UNCHANGED peerVars) /\
                                        SF_vars(MailOpens(s) /\ UNCHANGED peerVars)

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
        /\ ~queue[s] /\ ~psteer[s] /\ ~htimer[s] /\ ~wake[s] /\ ~cur[s] /\ ~old[s] /\ ~await[s]
        /\ turn[s] # "open"
        /\ turn[s] = "none" => (~agents[s] /\ ~Blue(s))

\* Another AI's message is never lost: every one sent and not yet given waits (or is held) in a session that is open.
MailKept == pending = Sum(mail, S) + Steered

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
    [][\A s \in S: ~((\E t \in S: Release(t) \/ Sweep(t) \/ Stop(t)) \/ CloseEvery)
                    => ((cur[s] \/ old[s]) => (cur'[s] \/ old'[s]))]_vars

\* A declaration whose job has ended (exited, or its wrapper killed), or that its machine has no record of, is released,
\* the AI's wait or not.
FinishedReleased == \A s \in S: ((cur[s] \/ old[s]) /\ job[s] # "running") ~> ~(cur[s] \/ old[s])
\* Waiting on a reply shows blue while what is pending may show (Glenn, 2026-12-12: "When you are waiting for her reply,
\* you should not have a grey pip, but a blue one.").
AwaitShowsBlue == \A s \in S: (AwaitLive(s) /\ PendingShows) => Blue(s)

\* The server holds a wait only while a reply may truly come (review of #1793): never one that ended and came back,
\* never on a peer blue only with what is pending, never on a peer out of credits with nothing running.
AwaitHeldOnlyIfLive == \A s \in S: AwaitHeld(s) => AwaitLive(s)

\* Blue iff some source of work is live: a turn, a sub-agent or background program, or, as the one rule allows, a
\* self-wake, a declaration of the current conversation or a wait on a reply.
BlueIffLive == \A s \in S: Blue(s) <=> Live(s)
=============================================================================
