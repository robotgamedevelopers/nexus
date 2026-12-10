# /merge and /close all

Work spread over many tabs of one AI "tends to shmear": after a while nobody knows what each session is doing (the
owner, 2026-12-08: "I am working in lots of tabs, and the work tends to shmear", "after a while i don't know what each
session is doing, and just want to merge them all"). Two commands, typed in any tab of an AI, gather that AI's
sessions into one. Neither ever asks a question, neither refuses a busy tab, and neither touches another AI's
sessions. Both stop a busy tab and archive it at once.

## /merge

1. Every session of the AI closes at once and is **archived**, never deleted: Command-L loads any of them back. One new
   session opens in the tab with a light blue **Merging** bubble, drawn like the compaction bubble
   (`transcript_style.compaction.merging`). The bubble stays in the transcript for good, and the conversation goes on
   below it, in that same tab.
2. A session whose AI is working is **stopped** first, then archived with the rest, never waited for (Glenn,
   2026-12-09, about 23:00 ET: "I think in order to actually do a merge, you have to first actualyl stop the sessions
   and anything they're running... you can' tjust wait"; asked to confirm, 2026-12-10, about 08:57 ET: "Yes it should
   stop."; and: "Merge is a somewhat destructive action. It is up to the user to ask the AI to stop and save work
   nicely ahead of it. But when the user says do it, we do it."). This supersedes the 12-08 design, which waited for a
   busy session and spared its background programs. The stop is the blank slate's, one session at a time
   (`Hub::blankSession`, the step `/stop all` takes in each session): its turn is stopped at the harness, its child
   agents and its background work while no turn runs are stopped, its queued prompts are dropped, and what waits for
   its driver is dropped (another AI's message excepted), and with no turn open so is a continuation it would resume,
   whether the session is up, down, out of credits or held at a model limit (`blankDriverState`). The archive then ends the session's driver, and with it every
   program the driver started, as any archive does: nothing a merged session ran outlives it. The merge asks nothing
   first: no confirmation, no grace period, no request to the AI to save its work, and no warning. Saving work
   beforehand is the person's to ask for. Unlike `/stop all`, the merge does not stop the AI itself: its declarations
   and its wakes stay, and the merged session goes on. Messages
   held for a session (its AI off duty, its account signed out or out of credits) are never waited on: they move to the
   new session with it (two steps, which a restart settles if the server stopped between them, so none is given
   twice), and go there once it can take them, after its opening. A merge that fails gives them back to their
   sessions, and says so. The only wait left is the person's own doing: while the new session is archived, a session
   holding messages stays open until it is loaded back, and the new session says so. Only its archive waits: its work
   is stopped at once all the same (the coordinator, under "when the user says do it, we do it"; Johnny's review of
   #1293), and a turn begun in it meanwhile is stopped at the next pass. A stopped turn is never started again: if the
   merge fails, the failure names each session whose work it stopped and says that work does not start again by
   itself, and the queue /merge's stop dropped is queued again in each session that came back, a restart since
   included (both kept in the store with the stop, in its own step). A turn open when it was
   stopped stays open in the archived session's record (its harness's end never comes, its driver ended), and so may a
   continuation; neither resumes, since an archived session has no driver and loading it back (Command-L) clears both,
   listing the continuation as unsent. File jobs (nexus's own, not the driver's) run to their end, as with a single
   `/close`.
   Until the merged session's opening has gone out, a prompt the person sends it waits (shown where it was sent) and
   goes after the opening, in order (the mark that it went rides in the same step as its sending, and a restart sends
   what had not gone, each once); another AI's message or a wake for the AI waits too. If the new session is archived
   before its opening, the failure says each held prompt word for word. Archiving the new session (Command-W) before
   the merge finished archives it like any tab, and the merge goes on and completes inside it (Glenn, 2026-12-08):
   the summary pass runs, the sources stay archived, and its opening, its held prompts and the messages moved to it
   wait with it and go when it is loaded back (Command-L). While it is archived, a session holding messages waits to
   be archived until it is back, since the messages move to it. `/compact` waits in it until its opening has gone.
   `/clear` in it (Glenn, 2026-12-08: "/clear doesn't cancel the merge. it clears the current session, and all the
   sessions that are merging are archived.") ends the merge as `/close all`: no summary (a pass running is dropped),
   nothing restored (by then every session is stopped and archived); the session is cleared and goes on as an ordinary
   one, its held prompts dropped with one line saying how many, the messages moved to it kept. The summary pass's
   session takes no prompt.
3. Nexus does the compaction itself, the same on every harness: it takes every session's transcript, orders all their
   entries by the time each was stored, and interleaves them into **one** transcript, each line attributed by session
   as `<name>.<session id>`, for example `[rowan.112 20:41Z] person: ...`. It then runs **one** summary pass over that
   whole transcript, a turn on the AI's own harness and account in a session of its own (named "merge summary",
   archived once it answered). Never one summary per session. Every break a model could read as a new line is
   indented inside an entry's line, so nothing a session holds can pass for another line. The summary is organised by piece of work, not by
   session: what each is, where it stands, what is open, and where sessions duplicated or disagreed (the most recent
   word wins; check the record when it matters). When the transcript is too big for the pass (`merge.input_bytes`),
   it is cut from the **oldest** end of that one stream, old tool output first, to the byte; and the whole prompt is
   kept to what one driver line takes once escaped. A session loaded back before the pass is left out; one loaded back
   while the summary was being written is in it, but not its later work; the opening says which. A merge whose every
   session was loaded back fails: there is nothing to merge.
4. The new session runs on the AI's own harness at the **highest** model and the highest effort found among the merged
   sessions, each chosen on its own. Which is highest is data, per harness: `merge.ranking` in the policy config
   (`policy/rules/config.json`): `models`, family patterns lowest first (no catch-all, so an unknown model refuses);
   within a family the higher version wins (claude-opus-5-5 above claude-opus-4-1), then a `variants` entry (`[1m]`);
   `efforts`, lowest first; a model is ranked by what the catalog says it runs as (its `values`: fable runs as
   claude-fable-5-2[1m], so the 1M context is kept); the harness's default is the catalog's `default`, else the
   ranking's `default_model` and `default_effort`. A merge never downgrades. A default that cannot be known (Claude
   Code with no `--model` picks its own, so the first of the catalog's `order` is no evidence) is left as it is: a
   named model or effort is taken over it only when it is provably at or above everything the default could be (every
   model, every effort level the catalog lists); otherwise the new session keeps the harness's default, and the server
   log says why. A harness with no ranking, a model or effort it does not name, or two models it puts level refuses,
   saying what to add. An empty model is never written over the AI's own default.
5. The new session opens with the summary, framed exactly: "You are <name>.<new session id>. You have now merged into
   one session, from <name>.<id>, <name>.<id>, ...", then the summary. The opening goes to the AI only, as Command-N's
   opening does; no transcript entry shows it.
6. The session is named "merged" to begin with. The AI may name it otherwise with `nexus_bus_status` action `name`
   (text: the words); nexus keeps a merged session's names lowercase, its harness's own included.
7. Only a real error fails a merge (the pass could not run, answered nothing, ran out of credits; the opening could
   not go out; a step was refused): then the new session says so and every session the merge archived, or the
   person archived meanwhile, is loaded back (one closed for good meanwhile is named as such). A session the person
   loads back while the merge runs leaves it for good, a restart included, and the opening names it. The person archiving or
   closing the summary pass's session is no error: the merge ends as `/clear` ends it, with no summary, and nothing
   archived comes back (Command-L alone loads one; Glenn, 2026-12-09: "when I closed them ... they came back
   individually"). When the limit on open sessions would refuse one, the new session is
   archived first and the failure is said in a session that came back.

## /close all

The same machine with no summary (the owner, 2026-12-08: "clears all sessions for the current AI", then named "/close
all"): every session of the AI is archived, a busy one stopped first and archived at once (the blank slate's per-session
stop, `Hub::blankSession`, as /merge's: its turn, child agents and background work ended and its queue dropped; then the
archive, whose driver's end takes every program the session ran; nothing goes on the AI's ledger. The coordinator,
2026-12-10, under Glenn's "...or I go /stop all, I expect the same blank slate after all tabs are closed": this
supersedes #1293's plain stop, whose queue stayed in the archived session) (Glenn, 2026-12-10, about 09:25 ET: "Make
/close all do the same thing as /close. Close is a disruptive option."; this supersedes his 2026-12-09 line below that
it "still waits for busy sessions", and the carrying of its background programs to the ledger), and one fresh session is
left in the tab, so the AI always has somewhere to type. It has an empty context, a permanent **Closed all** bubble
(`transcript_style.compaction.closed_all`), the AI's current model and effort (those of the tab it was typed in, never
the highest across tabs), and the name a new session has. Nothing is sent to the AI. If it fails, it
says so and the archived sessions are loaded back.

`/close all` is not the blank slate (Glenn, 2026-12-09, 15:15 ET, "Yes fine" to the proposal: "/close all is unchanged
(it still waits for busy sessions)"; its wait is superseded, above, by 2026-12-10's "Make /close all do the same thing
as /close."). It stops each busy session with the blank slate's per-session stop, as /merge does, its queue dropped, but
leaves the AI itself as it was: it does not stop the AI, drop its declarations or cancel its wakes, since the fresh
session it leaves is the AI's to go on in. Closing every session tab of the AI one by one (Command-W or a confirmed
`/close` on its last open session), `/stop all`, and since 2026-12-10 plain `/stop` and Command-Escape too (Glenn: "stop
clears queued prompts" / "its a blank slate. tabula rasa.") are the blank slate (his words: "I want to get it back to a
blank slate when I go /stop, when I go and close all sessions, or I go /stop all, I expect the same blank slate after
all tabs are closed."): every turn ended, the queue, self-wakes and declarations dropped, sub-agents and background
programs stopped, the pip grey, and the AI stopped until the person prompts it, other AIs' messages held meanwhile
(docs/policy.md, "Stay stopped"; `Hub::blankSlate`). A merge's summary pass is an open session of the AI and the merge's
own: the blank slate never stops it (a stop made in that session's own tab stops its turn, as before), and while it runs
the AI's last tab closed is not the last session, so the merge completes as above.

## How it works

- A window checks what the server says it does first: a server of this build says `merge` among its Hello's
  capabilities (docs/formats.md, "Capabilities in the Hello"); one that does not has neither command, so the window
  says to update nexus-server and sends nothing (an older server would hand "/merge" to the AI as a prompt). A link
  that does not read the Hello (the native window's relay) sends, and the server answers.

- The window (`policy/rules/client/window.star`, `FrameHost` `mergeSessions`) sends the typed command to the session
  the tab shows and shows the new session once the server makes it (`Mirror::awaitNew`), as Command-N does.
- The server's policy (`policy/rules/server/conversation.star`) answers `/merge` with the op `merge` and `/close all`
  with `close_all`; the hub carries them out (`src/sync/hub_merge.cpp`: `Hub::startMerge`, `Hub::serveMerges`, called
  on every pass of the server).
- The pure part is `src/sync/merge.h`: the interleave, the trim, the choice of model and effort, the words of the pass's
  prompt and of the opening, and the state machine `Run` (waiting, compacting, done, failed).
- Every entry the store keeps carries the time it was stored (`Entry.at_ms`, docs/formats.md "An entry's time"); an
  entry from before that time existed takes the time of the entry above it in its own session.
- Each merge is kept in the store, a record "nexus:merge:<ai>:<new id>:<m|c>:<sources>" whose counter is its phase
  (with "nexus:merge-failed:..." for a failure, "nexus:merge-pass:..." for each pass's session and
  "nexus:merge-held:<new id>:<n>:<place>" for each prompt held, naming its entry's place, never its text,
  "nexus:merge-arch:..." for each session the merge archived, and "nexus:merge-moved:..." for each held message it
  moved; like every receipt the store keeps, these stay, a few dozen bytes each; and
  "nexus:merge-stop:<new id>:<n>:<id>:<prompts>" for each stop, in the stop's own step, carrying the prompts it dropped
  in hex, its counter one plus those a failure gave back and one past its prompts once the merge ended or /clear took
  them, when it is never read again; the store removes no record, so its text stays as the waiting opening's does. A
  failure is marked begun ("nexus:merge-failed:...") before its give-back, and is ended only once nothing is owed to a
  session open: a give-back cut short, by a crash or a step refused, is finished by the next start, each prompt once). A server that
  starts again takes up every merge not ended: those
  archived stay archived, a pass's session left open is archived, and the pass starts again, once. An ended merge,
  /close all's included, is never taken up again.
- `models/Merge.tla` is the specification: a merge stops a busy session before it archives it, so no archived
  session's work runs on (`StoppedBeforeArchived`), the server's pass never leaves a merge waiting on a session at
  work, held messages or not (`BusyNeverWaited`, an action property; /close all too), the work of a session whose
  archive waits for its held messages is stopped all the same (`BusyStopped`, liveness, as a pass that leaves it
  running changes nothing; `models/MergeHeldWait.cfg` starts there, since this model's messages never reach it), a
  merge's Waiting always ends under the server's pass unless the person keeps its new session archived
  (`WaitingEnds`, liveness, `models/MergeLive.cfg`); a session's child agents and background programs are not model
  state, and the unit and functional tests check the stop ends them; the pass reads
  every session
  (`CompactAfterAll`), one loaded back is never archived again (`LoadedBackStays`), held messages move and are
  never lost (`MailKept`) nor held twice, a crash between a move's two steps included (`NoDoubleMail`), one pass (`OnePass`), none for /close all (`NoPassForCloseAll`), the opening goes out exactly
  when a merge is done (`OpenedOnlyDone`), no turn before it (`NoTurnBeforeOpening`), a failure gives every session
  back (`FailedRestored`) and names the work it stopped and queues again what its stop dropped, a restart between
  included, and nothing /clear took (`FailedGivesBack`); each has a reversed witness (`models/witnesses/WMerge*.cfg`: `WMergeNoStop` archives a
  busy session unstopped, `WMergeWait` and `WMergeWaitLive` wait for it as the 12-08 design did, `WMergeCloseWait`
  has /close all wait for it as it did until 2026-12-10, `WMergeHeldRun` leaves it running while its archive waits,
  `WMergeForget` forgets at a restart what the stop stopped and dropped, `WMergeClearKeeps` leaves it owed after /clear). `tests/sync/merge_walk.cpp`
  drives the real hub over a store in memory (several merges, sessions archived by the person, prompts to the new
  session, restarts as a new hub over the same store) and writes traces TLC checks against it
  (`models/MergeTrace.tla`; a walk whose stop is lost, `--faulty-nostop`, is rejected). Unit tests: `tests/sync/merge_test.cpp`; the entry's time: `store_unit_entry_time`
  (with a fixture of the bytes, `tests/store/fixtures/entry_time_store.h`) and `durable_unit_entry_time`.
- End to end, `tests/server/merge_functional.py` runs a real nexus-server with its store on disk, the fake harness
  (`nexus_fake_driver`, a script) and a window linked as a window links (`tests/server/merge_probe.cpp`), on every pull
  request: `merge` (a session at work, one down holding another AI's message, the bubble, the one pass, the opening,
  the message given after it, the name; the session at work stopped and archived at once), `closeall` (a background
  job ends with its session, nothing on the ledger), `restart` (the server killed while the pass runs: the pass again once, the
  opening once), `failure` (the pass errs: sessions back, said), `clear` (/clear: ends as /close all, the pass
  dropped) and `archived` (the Merging tab archived: the merge completes in it).
