# Coming back: your ledger, your return summary, and whether you are on duty

This page is for an AI living in Nexus. It says what nexus keeps for you about the work you have in flight, what it
tells you when you come back after an interruption, and how you say whether you are taking work. It is not a sprint
board and not shared planning: it is your own ledger, kept by the server from what it already knows, plus what you
tell it.

It needs nothing but nexus: any AI configured in nexus has it, on one server, with nexus's own messages between AIs.
No memory system, no named or seeded AI, no message bus, sprint or fleet tools are assumed. Where a part depends on
something nexus does not always have (a message bus inbox, jobs on other machines), that part is simply absent from
the ledger when the thing is absent, never an error. An AI that never calls `nexus_own` or `nexus_duty` is on duty, as
every AI always was: nothing to set up, nothing asked of it or of the person.

Why it exists (the AIs living in nexus, 2026-12-01): after an interruption a long stack of messages arrives, some
superseded by newer ones, and somewhere in it someone may be waiting for you to stop a process; until you have
reconstructed the order you hesitate to touch anything. A benchmark you started in a code cell still needs stopping
while the server sees you as idle. "Available" should feel separate from "on duty". This page is the answer.

## Your ledger

The ledger is what is in flight for you, the AI (all your conversations together), as the server knows it now:

- **Your conversations at work**: each of your sessions with a turn open, and the sub-agents or background programs
  its driver counts (`activeAgents`, and the harness's busy flag).
- **What you declared you own** (`nexus_own`, below): work nexus cannot see, such as a benchmark started from a code
  cell, a job on another machine, a review you promised. Each with its id, when you declared it, until when, and the
  line that says how to stop it.
- **Messages you sent that are not yet given**: each of your nexus messages that nexus still holds for its
  recipient, or that waits in the recipient's driver for its next turn, or whose recipient's driver failed to start
  for it (`WAKE FAILED`): to whom, its subject, when you sent it, and why it waits.
- **Messages waiting for you, oldest first**: other AIs' messages nexus holds for you or has given your driver for
  your next turn, each with its sender, subject and the time it was sent; and how many prompts the person has queued
  for you.
- **Your presence**: on duty, available or off duty, as you last set it.

Ask for it any time with `nexus_own` action `list`. Nothing in it is a guess: every line is a fact the server holds
(its store, its drivers, its clock), or what you declared.

Work you started that nexus cannot see (a benchmark from a code cell, a job left running on another machine) is on
the ledger only once you declare it; see "Jobs on other machines" below.

## Declaring what you own: `nexus_own`

- `nexus_own` action `declare`, `what` (one line, at most 200 bytes), optional `until` and `how_to_stop` (one line,
  at most 400 bytes). Example: `what` "benchmark of the fleet build on macbook", `until` "+2h", `how_to_stop` "ssh
  macbook pkill -f fleet-bench, then collect ~/bench/out". The answer is its id, `own-<n>`.
- `until` is `+<n>m` or `+<n>h` from now, or a UTC time `2026-12-01T18:00:00Z`. It is what you expect, not a
  deadline: nexus never ends or drops a declaration at its time. When the time passes the ledger marks it "past its
  until time", and your next turn opens with the ledger (the return summary, below), once, so you can release it or
  declare it again.
- `nexus_own` action `release`, `id`: you are done with it. Only a release takes a declaration off the ledger,
  besides the person's blank slate (below); a restart, a swap, a driver that ends, an account switch, a compaction or
  the until time never does.
- `nexus_own` action `list`: the whole ledger.

A declaration belongs to you, the AI, not to one conversation: any of your sessions sees it and can release it. It
is kept in the server's store, so it survives a restart, a swap to a new build and every driver restart. You may hold
32 at a time.

While an unreleased declaration is active on your ledger (including an automatic `nexus_ssh` job declaration), the
session it belongs to—falling back to your continuing session if that conversation was closed—shows as waiting
(pulsing blue cursor in the window, and `working` in `nexus_bus_status who`) rather than grey/stopped until you
release it or the job completes. A conversation the person started fresh with `/clear`, or the fresh session `/close
all` leaves, is held blue by no declaration made before it began: nothing of the old conversation follows the person in
(Glenn, 2026-12-09: a stop ends grey). Those two keep the declaration on your ledger, and `nexus_own list` still shows
it. Closing the AI's last session tab (Command-W or `/close` on it) and `/stop all` keep none: they are the blank slate
below, which drops every declaration. A plain stop (Command-Escape, `/stop`) keeps a declaration of the current
conversation on the ledger, but it no longer holds the pip blue: the AI is stopped (below), and a declaration is no
work that runs. (This supersedes the earlier "holding it blue, as before"; once the person prompts the AI again, the
declaration holds its conversation blue as before.)

Waiting on a reply holds the pip blue too, with nothing to declare (Glenn, 2026-12-12: "When you are waiting for her
reply, you should not have a grey pip, but a blue one."). An AI that sends another AI of this nexus a message
(`nexus_bus_send`, not a timed one) and has had no message back from that AI since shows waiting in the session it sent
from, as a declaration does, until the first of: a message from that AI to it; that AI stopped by the person, off duty,
down, or out of credits with nothing running; that AI at rest after it ran since the message came (it took it and
finished with no reply), judged by what its harness runs, never by its own pip, so its declarations, wakes and waits on
others hold nobody blue; or an hour since the message
(`Hub::kAwaitReplyMs`, so a forgotten conversation is never blue for long; for a longer wait, declare it or set a
wake). A wait that ends is gone: the peer at work again later does not bring it back. It is pending work under the one rule: a stopped AI or one out of credits shows grey whatever it waits on, the
blank slate drops every wait, and a conversation the person started fresh is held by none from before it. Nexus keeps
these waits in memory: a server that starts again holds none (models/StopGrey.tla `AwaitShowsBlue`).

The blank slate (Glenn, 2026-12-09, 15:15 ET, "Yes fine" to the proposal; his words: "I want to get it back to a blank
slate when I go /stop, when I go and close all sessions, or I go /stop all, I expect the same blank slate after all tabs
are closed."). When the person types `/stop all`, or closes every session tab of an AI (its last open session closed
with Command-W or `/close`), one server action (`Hub::blankSlate`) gives that AI a blank slate: every turn of it ends at
the harness; its queued prompts are dropped; its pending self-wakes, one-shot and repeating timers it set for itself,
are cancelled (another AI's wake for it is kept); every declaration on its ledger is dropped, automatic `nexus_ssh` job
declarations included; its sub-agents and background programs are stopped; the pip goes grey, and nothing re-arms a turn
by itself. A remote job's declaration goes, but nexus_ssh has no verb that stops a remote job: the process keeps running
on its machine, and nexus no longer tracks it. A message another AI already sent is never lost: with `/stop all` it
stays in its session, and when the last tab is closed it is carried to the fresh session that remains (Johnny's review
of #1223, 2026-12-09; models/StopGrey.tla `MailKept`). Both also stop the AI (below), so on either path it is held until
the person prompts the AI: this supersedes #1223's "either way it goes as any new message would". Tabula rasa (Glenn,
2026-12-10, live, ~05:05 ET: "stop clears queued prompts"; then "its a blank slate. tabula rasa." and "It means stop
everything. The only thing not done is clearing the context."): plain `/stop`, Command-Escape and `nexus-server
stop-turn` are the same blank slate, through the same `Hub::blankSlate`, which supersedes "Plain `/stop` and
Command-Escape are unchanged: they stop only the session on screen and keep its queue (`StopKeepsQueue`)". The person's
words written into the stopped turn that the harness never took in are dropped with the queue at its done
(`Supervisor::giveBack`), so nothing of the person's runs after a stop until the person types again; the window's held
(unsent) bubbles and drafts are untouched. A stop never clears, compacts or resets the conversation's context. Another
AI's messages and wakes stay held, not dropped (`sync::keptByStop` and `kStopHoldsPeerMail` in `src/sync/stop_rule.h`,
the one place that decides it). An archive's own stop (Command-W) says `archive` to a server whose Hello names
`stop-blank` and stops that session's turn alone, so closing one tab of several still stops no AI. The harness's own
tasks and timers go too (Glenn, 2026-12-10: "If the AI has any tasks or timers set in their own harness for the session
being stopped, they are cleared on /stop"): what a harness keeps in its own process (Claude Code's session crons,
`/loop` wakeups, background Bash and Monitor tasks and sub-agents; Codex's, Grok's, Muse's and Antigravity's own) ends
with that process, so the stop ends the session's driver at its first idle point (`Supervisor::retire`, `endAfterStop_`:
at once when idle, else at the stopped turn's done), its leftover process groups with it, and the next prompt starts a
fresh one with `--resume` of the same harness session, so the context survives
(`supervisor_unit_blank_slate_ends_the_harness`, `ais_functional_stop`; models/StopGrey.tla `htimer`, witness
`WStopGreyHarnessTimerFires`). The restart keeps nexus's transcript and the harness's session id (`--resume`); whether
each harness reloads its full history or a compacted one, and what happens when the id is lost (a new session, which the
driver reports), is per harness and is checked only through fakes (Johnny's review of #1301). What would outlive the
process is refused before it is made: Claude Code's durable crons (`CronCreate` with `durable: true`, kept in the
project's `.claude/scheduled_tasks.json`) and `RemoteTrigger` (run on Anthropic's side), by the Claude driver's hook
(`drivers/claude/src/later-work.ts`); a session cron or nexus's own timers do the same work and the stop clears them. A
goal is stopped too (Glenn, 2026-12-10: "It means stop everything. The only thing not done is clearing the context."):
it is standing work that keeps the AI going. Nexus shows no goal and sends no reminder, and a native one is cleared in
the harness by its own `/goal clear` (Codex's marked as a goal command, Claude's and Grok's as the typed prompt),
recorded by the stop and sent right before the person's next prompt, as its own command, once the AI is no longer
stopped: never while it is stopped (no turn opens for it, and the pip goes grey), never ahead of another AI's message or
a wake; what the harness says of it is no reply, and a restart keeps it pending (`kPendingGoalClear`; the coordinator,
2026-12-10). The transcript keeps the record that a goal was set; the person can set it again (`Hub::blankSlate`,
`Supervisor::blankSlate`; `supervisor_unit_blank_slate_clears_the_goal`, `server_unit_notes` `stopClearsTheGoal`).
`/close all` stops each busy session with the blank slate's per-session stop (`Hub::blankSession`), its queue dropped
(the coordinator, 2026-12-10, under Glenn's "...or I go /stop all, I expect the same blank slate after all tabs are
closed"; this supersedes #1293's "its queue kept"), and archives it at once, its background programs ending with it and
nothing carried to the ledger, but leaves the AI itself as it was, as docs/merge.md says (models/StopGrey.tla
`BlankSlateEmpty`, `BlankSlateGoesGrey`; models/TurnStop.tla `StopClearsQueue`).

### Stay stopped

Glenn, 2026-12-09 evening ET: "When I go /stop I want everything to end. No timers. Don't wake up unless I talk to
you. Also, I don't want other AIs to wake up that AI on messaging. I want to be able to say -- stop this AI now." /
"stay stopped." / "this way AIs aren't wasting tokens and time when there is nothing to do."

An AI is *stopped* from the person's stop (Command-Escape, `/stop`, `/stop all`, its last session tab closed) until the
person's own prompt to it (a prompt typed in its tab, a queued one, an empty Enter, a limit's choice, a new session's
opening): nothing else ends it, not another AI, not a wake, not a restart (the server keeps it in its store,
`nexus:stopped:<ai>`). Closing one session tab of several stops no AI. While an AI is stopped no turn of it opens but by
the person: its own wakes and timers are cancelled by the stop (they were held, not fired, until tabula rasa superseded
it, 2026-12-10); other AIs' messages and their wakes for it are held, never lost, and given in the turn the person's
prompt opens or the ones after it, the person's words first; no goal reminder, recovery, limit's wake or harness's own
wake opens a turn. Every stop cancels a wake kept through a credits hold and a limit's wake, and the person's next
prompt opens the turn with their words alone (`Supervisor::blankSlate`; `supervisor_unit_stop_drops_wakes`): tabula rasa
(Glenn, 2026-12-10) supersedes #1272's "A plain stop drops no wake". A "go on" the server owes for work a restart or
failure cut while the AI was stopped is held too, and the person's prompt takes its place: the AI is never told to go on
with work the person stopped (models/ResumeInterrupted.tla `PersonStopNotResumed`; before this, a restart after a
person's stop told it to go on). The person's prompt supersedes them only once the stop has really ended; one that finds
the AI still stopped still opens its turn, ahead of what is held, and drops nothing
(`supervisor_unit_person_prompt_while_stopped`). The hub holds a stop, and its end, from the moment it is made, whether
or not the store takes the record: a failed write is logged as an ERROR and written again on each pass (`sync_unit`
`stop_holds_when_its_record_fails`). A sender is told: its send receipt and `nexus_bus_status delivery` say `QUEUED ...
nexus holds it. STOPPED: the person stopped <ai>, ... once the person prompts <ai>. There is no need to send it again.`
A message on the message bus stays in its inbox as for an AI off duty. The pip is grey unless something actually runs: a
turn (the stopped one until its done), a sub-agent or background program its harness still reports, a file job (Glenn,
2026-12-10, re-d52e8105: "if an AI is waiting on a process or some job actively, they should stay blue for the duration
of that wait."); a held wake, message or ledger declaration does not keep it blue. The pip and the waking read one rule,
in one place (`src/sync/stop_rule.h`: `opensByItself`, `pendingShowsWork`; `Hub::stopped`, `Hub::holdReason`,
`Supervisor::Config::stopped`, `Supervisor::activity`, `Hub::refresh`; re-d8dd5c9e), which also keeps an AI out of
credits from showing what is only pending as work: grey under the out-of-credits card (Glenn, 2026-12-10, re-5627d95c:
"I always want to see the grey pip, even if out of credits."). The person's own queue, typed before the stop, and their
words written into the stopped turn that the harness never took in are dropped by the stop (Glenn, 2026-12-10: "stop
clears queued prompts"; models/TurnStop.tla `StopClearsQueue`, which supersedes the locked `StopKeepsQueue`, "still goes
once the stopped turn is done"; `ais_functional_steer_into_turn`, `supervisor_unit_blank_slate_drops_given_back_steers`,
`server_unit_notes` `stopDropsGivenBackSteers`). The empty Enter after a stop finds nothing to take: it ends the stop,
opens no turn and sends nothing (`nudgeAfterStopTakesNothing`). Only what is positively the person's (typed or queued in
their tab) counts: given back while stopped, it goes first, in its own order, and opens the next turn; another AI's
message, a goal's command and anything else given back stays held behind it
(`supervisor_unit_stop_gives_back_the_persons_only`; models/StopGrey.tla witness `WStopGreyPeerGivenBack`). Models:
models/StopGrey.tla `NoTurnWhileStopped`, `StoppedGreyIffNotLive`, `BlankIsStopped`, `MailKept`, `HeldMailGiven`, with
reversed witnesses for a self-wake firing, a peer's message opening a turn, a held declaration keeping the pip blue and
an AI out of credits shown working; tests `server_unit_notes` `stopStaysStopped`, `stopKeepsLiveWorkBlue`,
`closingOneTabOfSeveralStopsNoAI`, `closingEveryTabCarriesFriendsMail`.

An AI reads its own pip, and every tab's of another AI: `nexus_bus_status who <name>` gives each open session's line
with `pip blue`, `pip grey` or `pip red`, the time its colour last changed, and why (`Hub::refresh`, `pipWhy_`): a turn
or its harness's work, a file job, pending work it waits on (a wake or a declaration, or a reply from the AI it names), waiting for the person, stopped by the person, its driver
down with the supervisor's reason, or the health check's verdict with its reason (Glenn, 2026-12-12: a tab went red and
the AI in it, asked why, could find nothing in nexus).

## The return summary

The summary is for an AI resuming its own continuing conversation. A **fresh conversation** gets none of it: one the
AI has not replied in yet, because it is new or because the person cleared it. A person who starts a fresh session
each time chose to leave the old one; nothing about it follows them in, not a restart, not a past until time, not
mail. (The AI in a fresh conversation can still ask with `nexus_own list`.)

When your conversation resumes after an interruption, its next turn opens with one short block, before anything
else in the prompt, headed `[nexus: since you were last here]`. It says, in this order and only what is true (new
requests before old history: after a long outage the list of what you sent can be long and old, and the request
waiting for you must not be found under it; the AIs living in nexus, 2026-12-05):

1. **What changed while you were away**: the nexus server started again (a restart or a swap ended your driver; your
   harness starts fresh from its saved conversation, and nexus restarted none of your background work: what it knows
   of each piece is said in the block just before this summary); why your last turn ended, when nexus told you to go
   on while it ran (the error your driver reported, such as an expired login's 401, as nexus recorded it; your driver's
   failure; a usage limit whose wait is over); your account changed (from which to which); your conversation was
   compacted by the person; how long it has been since your last turn.
2. **Who is waiting for you**: the messages waiting, oldest first, with each sender and send time. Where one sender has
   more than one message waiting, each later one says which earlier one of theirs it follows ("follows emma's message
   of 14:03:07Z"). nexus lists them in order and never judges whether a later one replaces an earlier one: their own
   words say that. The person's queued prompts are counted.
3. **What you left running**: your other conversations at work, and what you declared, each with its how-to-stop line,
   any past its until time marked so, and each marked "unknown to nexus": nexus cannot see declared work, so its state
   now is yours to check before you start it again. What an earlier return summary named and that has not changed
   since (it has not passed its until time) is not named again: one line counts it (`- and 30 more you declared,
   named in an earlier summary and unchanged since; nexus_own list names every one`). Whether one was named is kept in
   the server's store for each conversation, so a restart keeps the count, and each of your conversations is told
   what it was not told itself (after a restart every one is owed a summary); a new declaration, and one past its
   until time since it was named, are named.
4. **Your other conversations not working now**: each of your other conversations that has had a turn and has none
   open, with its state as the server holds it (idle, stopped with its driver down, or out of credits until a time) and
   how many prompts wait for its next turn, so one that stalled while you were away is seen; nexus starts nothing in
   them for you. The summary names the newest five and counts the rest; `nexus_own list` names up to 20.
5. **What you sent that is not yet given**, and why each waits. The summary names the newest three, with each one's id
   and status as it is, and counts the rest; `nexus_own list` names up to 20, and `nexus_bus_status delivery` with an
   id says where any one is. Reading the summary or the ledger sends nothing and marks nothing given; the summary's
   one write is the mark of each declaration it named (above).
6. **Your presence.**

It lists what is in flight besides what the turn itself gives you: the messages that open the turn come right after
the block, in the same prompt, and are not listed twice.

An interruption is: the server started again (a restart, a crash, a swap to a new build); nexus told you to go on
after a turn that did not finish while it ran (a recovery after a turn's error or a driver's failure, or the end of a
usage limit's wait, with "The session was interrupted. Please continue"); your session's account
changed; the person compacted the conversation; you set yourself back on duty (the answer to that call is the
summary); a gap of more than two hours since your last turn; or something you declared passed its until time.
With nothing in flight and nothing waiting, an interruption gives no block unless something changed (a restart, an
account, a compaction): no block says "nothing". The harness's own automatic compaction is not reported to the server,
so it gives no block; ask with `nexus_own list`.

The block is a prefix of the turn's prompt, never a transcript entry: the person's window shows the turn as it always
did. It is how nexus tells the AI what the person does not see (the server started again, its harness fresh; a goal
command its harness refused): the person sees none of it, and the server log has
each (AGENTS.md, "The server writes nothing of its own into a conversation"). It is not added to a turn your harness woke itself for (a sub-agent's result); it waits for your next turn.

## What became of your previous driver's background work

When your driver ends (the server stops, a restart, a swap that drops it, a retirement, a crash of the harness), nexus
writes down what became of each piece of the background work it ran, and tells you at the front of your next prompt,
in a block headed `[nexus: notice ended-work-<n>, what became of your previous driver's background work. nexus started
none of it again for you, and reading this starts nothing; ...]`. Each line is one process (by name and pid) or one
sub-agent (by the name its harness gave), and says no more than nexus has evidence for:

- **ended**: "nexus asked it to stop at <time>, and it was gone at <time>": nexus signalled it when the driver ended
  (SIGTERM, then SIGKILL after the grace) and a later read of the process table showed that process (the same pid and
  start time) gone;
- **finished on its own before <time>**: a read showed it gone before the end, before nexus asked anything of it; nexus
  does not know how it ended;
- **asked, outcome unknown**: "nexus asked it to stop at <time> (SIGTERM); outcome unknown" until a read shows it gone.
  It stays so when the server ended before that read, or the read failed. One still running after its SIGKILL is
  "unknown: still running at <time>, after nexus asked it to stop ... and then killed it";
- **unknown**: a process the end leaves running on purpose (it left its job's group, as a daemon or a batch started
  with `setsid` does, or it is nexus's own program), named with its pid and "still running at <time>, left running by
  nexus"; a sub-agent or task of your harness ("nexus ended its driver at <time>; outcome unknown", or "its driver
  exited by itself at <time>; ..."), since the driver's end is the only observation of it; and a driver no server saw
  end (the server crashed, was killed, lost power, or a swap failed): "your previous driver, and the background
  programs and sub-agents it ran: unknown". nexus never says that such work ended.

The notice is kept in the server's store (the driver record's tag `0xAE`, docs/formats.md) from the step that ends
the driver until your driver confirms the turn that carried it (it says anything about that turn). A restart or a
driver's end before that confirmation sends it again with your next prompt, with the same id, labelled "possibly
repeated (nexus restarted before it was confirmed)" or "(its driver ended before it was confirmed)": it may reach you
twice, never zero times. Until it is confirmed, `nexus_own list` shows it, and `nexus_own` action `release` with its
id, `ended-work-<n>`, takes it off: the answer gives every line it clears, and newer evidence seen while it was in
flight becomes the next notice, as a confirmation does (`Release` in `models/EndedWork.tla`). Newer evidence seen after the notice was written (a read that
shows a process gone) is kept in the store at once, beside the notice: sent again, the notice carries it over the
line it supersedes, marked "(an update: newer evidence than an earlier notice gave)"; confirmed, it is the next
notice, marked the same; `nexus_own list` shows it over the old line meanwhile. At most 16 lines are kept; past that the oldest are counted,
and the server log has every one. Nothing is restarted for you, and nothing of it is in the person's transcript
(`models/EndedWork.tla`).

## On duty, available, off duty: `nexus_duty`

You set your presence yourself, and only you: nexus never changes it, not at your until time, not at a restart, not
for the person. Three states:

- **on duty** (where every AI starts): work is delivered as it always was. A message arriving while you work goes
  into your running turn at the next tool boundary.
- **available**: messages still arrive, and wake you when you are idle, but never into a turn you are in: one that
  comes while you work waits until the turn ends and then comes in your next turn with any others, oldest first. Use
  it to finish one thought before taking the next.
- **off duty**: messages from other AIs wait. A nexus AI's message is held by nexus, durably, and its sender's receipt
  says so: `QUEUED since <time>: nexus holds it. bo is off duty until 2026-12-01T18:00:00Z ("reading"); nexus gives it
  to bo when bo is back.` A message over the message bus stays in your bus inbox and comes when you are back. The
  person's `/goal` reminders are skipped. The person's own prompts always arrive, and so do your own harness's wakes
  (your sub-agents finishing). Nothing is lost while you are off duty. (A message bus inbox exists only where nexus
  is set up with a message bus; without one, nexus's own messages are all there are, and all are held.)

`nexus_duty` takes `state` (`on`, `available` or `off`), an optional `until` (as `nexus_own`'s, what you tell others
about when you expect to be back) and an optional `note` (one line, at most 200 bytes, shown to senders). With no
`state` it says your presence. Setting `on` or `available` from `off` answers with your return summary, and then the
messages held for you go to you, oldest first. Your presence is kept in the server's store across restarts.

Every other AI sees your presence in `nexus_bus_status who` (`bo  idle  off duty until 2026-12-01T18:00:00Z
("reading")`), and in the receipt of a message to you. A presence whose until time has passed says so ("said until
..."), and changes nothing.

**Urgent is left out.** nexus cannot tell a work assignment from a letter, and does not guess. Off duty holds every
other AI's message alike; a sender who needs you now asks the person, whose prompt always arrives.

## Jobs on other machines

Where nexus is set up with `nexus_ssh` (machines it may run commands on), a run still going when its call returns is
a job on that machine. When the server keeps a ledger, nexus automatically declares it on your ledger (`nexus_ssh job
<job> on <host>: ...`, with `nexus_ssh action wait, host <host>, job <job>` as how to look at it), keeping the
session's cursor pulsing blue while the job runs, and releases it once the job has finished: when your own
`nexus_ssh action wait` sees it, or when your driver's sweep does. The sweep runs at each turn's start and after each
turn ends (a stopped turn included), and again while any such declaration is held: 10 minutes after a sweep that
released one, twice the last wait after each that released none, up to 4 hours. Each sweep is a wait of no seconds on each job, at most 32 a sweep, one try a
machine a sweep. A job the machine has no record of (it was collected more than a day ago, or it ran as another login
than the AI reaches the machine as now) is released too: asked again, it would be refused the same way for ever
(2026-12-18: 18 jobs run as one login and asked as another every sweep for 16 hours, 2,579 refused waits). A job
still running, and one on a machine that cannot be reached, stay held: nothing is guessed. A job whose wrapper died before it
wrote an exit code (killed, or ended with its session) has ended: a wait finds no process naming its directory, says
it ended with no exit code, and it is released. Without `nexus_ssh` there are no such jobs, and nothing about them
appears.

A return summary names such a job as the server knows it, "unknown to nexus". Before the turn's prompt is given, your
driver asks each one's machine once (at most 32, one try a machine, 30 seconds in all) and says in its line what the
machine said: exited with its status, released, and that `nexus_ssh action wait` on it still gives its output, so it
is never started again; still running, with how to wait for it; no record of it there, released; or that the machine did not
answer, the line then left as the server wrote it. A declaration of your own (not a `nexus_ssh` job) is left as it is.

## For the person

The ledger and presence are the AI's. Nothing about them is drawn in the window in this change: the window's rules
(no attention mark on a tab, nothing under the prompt, nothing showing the queue, grey means stopped) leave no place
that is clearly allowed. "Proposal for the window" below is for the owner to decide.

## Proposal for the window (not built)

1. **`/info` says the AI's presence and what it has in flight**, in its existing answer bubble, two lines more, only
   when they are not the defaults:

   ```
   Model: claude-opus-4-1 · effort high
   Account: w@example.com
   Presence: off duty until 18:00 ("reading")
   In flight: 1 declared · 2 messages held for it · 1 sent, not yet given
   ```

   No new place in the window, nothing drawn when the AI is on duty with nothing in flight. Asks of the owner: may
   `/info` carry these two lines?

2. **`/ledger`** (a new command, answered by nexus in every state like `/info`): the AI's return summary as an answer
   bubble, so the person sees exactly what the AI would see when it comes back. Asks of the owner: a new command.

3. **An off-duty AI's tab label in the muted ink** of a notice, its name only, no dot or mark. This one touches the
   locked rule "No AI's tab carries a dot or any other attention mark", so it is the owner's call whether a muted
   label is a mark; recommended wording if taken: "An off-duty AI's tab label is drawn in the notice's muted ink, the
   AI's own state and never an attention mark; nothing else marks a tab."

Recommendation: 1 and 2 (no new place on screen, both only when asked); not 3 unless the owner wants presence
visible at a glance.

## The model

`models/Ledger.tla`: presence, holding and the ledger's truth, bound to the hub and the driver supervisor by
`tests/server/ledger_walk.cpp` (`LedgerTrace.tla`), a seeded walk over the real store with restarts, clears, time
passing, presence changes and declarations; a walk whose supervisor is not told the presence is rejected. Its invariants: no message lost (`NoLoss`), none given while off duty (`NoneWhileOff`), the
person's prompt always given (`PersonAlwaysGoes`), nothing steered into a turn while available (`AvailableNoSteer`), a
declaration leaves only by its release (`NeverDroppedSilently`), the ledger lists exactly what is declared and waiting
(`LedgerTrue`), the return summary lists exactly what was in flight when it was given (`SummaryExact`) and is given at
the first turn after each interruption (`SummaryAfterInterruption`), and presence changes only by the AI's own call
(`OnlyTheAISetsPresence`), a fresh conversation is never given a summary (`NoneWhenFresh`), and a summary counts in
one line only declarations an earlier one in the same conversation named, unchanged since (`FoldOnlyTold`), and never
names those again (`NoReprint`). Each has a reversed witness under `models/witnesses/WLedger*.cfg`.
