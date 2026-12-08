# /merge and /close all

Work spread over many tabs of one AI "tends to shmear": after a while nobody knows what each session is doing (the
owner, 2026-12-08: "I am working in lots of tabs, and the work tends to shmear", "after a while i don't know what each
session is doing, and just want to merge them all"). Two commands, typed in any tab of an AI, gather that AI's
sessions into one. Neither ever asks a question, neither refuses a busy tab, and neither touches another AI's
sessions.

## /merge

1. Every session of the AI closes at once and is **archived**, never deleted: Command-L loads any of them back. One new
   session opens in the tab with a light blue **Merging** bubble, drawn like the compaction bubble
   (`transcript_style.compaction.merging`). The bubble stays in the transcript for good, and the conversation goes on
   below it, in that same tab.
2. A session whose AI is working is **waited for**, never stopped: nexus archives it once its live turn (and its child
   agents) end. A session that is down, out of credits or held at a model limit is merged from its transcript as it
   stands. Background programs a merged session's driver started are **not killed** when it is archived: each goes on
   the AI's ledger (`nexus_own list`) with its pid, its process group and how to stop it.
3. Nexus does the compaction itself, the same on every harness: it takes every session's transcript, orders all their
   entries by the time each was stored, and interleaves them into **one** transcript, each line attributed by session
   as `<name>.<session id>`, for example `[rowan.112 20:41Z] person: ...`. It then runs **one** summary pass over that
   whole transcript, a turn on the AI's own harness and account in a session of its own (named "merge summary",
   archived once it answered). Never one summary per session. The summary is organised by piece of work, not by
   session: what each is, where it stands, what is open, and where sessions duplicated or disagreed (the most recent
   word wins; check the record when it matters). When the transcript is too big for the pass (`merge.input_bytes`),
   it is cut from the **oldest** end of that one stream, old tool output first.
4. The new session runs on the AI's own harness at the **highest** model and the highest effort found among the merged
   sessions, each chosen on its own. Which is highest is data, per harness: `merge.ranking` in the policy config
   (`policy/rules/config.json`), model patterns and effort levels each lowest first. A harness with no ranking, or a
   model or effort the ranking does not name, refuses the merge with a message that says what to add.
5. The new session opens with the summary, framed exactly: "You are <name>.<new session id>. You have now merged into
   one session, from <name>.<id>, <name>.<id>, ...", then the summary. The opening goes to the AI only, as Command-N's
   opening does; no transcript entry shows it.
6. The session is named "merged" to begin with. The AI may name it otherwise with `nexus_bus_status` action `name`
   (text: the words); nexus keeps a merged session's names lowercase, its harness's own included.
7. If the merge fails (the pass could not run, answered nothing, ran out of credits; a step was refused; the new
   session was closed), the new session says so and every session the merge archived is loaded back.

## /close all

The same machine with no summary (the owner, 2026-12-08: "clears all sessions for the current AI", then named
"/close all"): every session of the AI is archived (a busy one waited for; background programs carried to the ledger),
and one fresh session is left in the tab, so the AI always has somewhere to type. It has an empty context, a permanent
**Closed all** bubble (`transcript_style.compaction.closed_all`), the AI's current model and effort (those of the tab it
was typed in, never the highest across tabs), and the name a new session has. Nothing is sent to the AI. If it fails, it
says so and the archived sessions are loaded back.

## How it works

- The window (`policy/rules/client/window.star`, `FrameHost` `mergeSessions`) sends the typed command to the session
  the tab shows and shows the new session once the server makes it (`Mirror::awaitNew`), as Command-N does.
- The server's policy (`policy/rules/server/conversation.star`) answers `/merge` with the op `merge` and `/close all`
  with `close_all`; the hub carries them out (`src/sync/hub_merge.cpp`: `Hub::startMerge`, `Hub::serveMerges`, called
  on every pass of the server).
- The pure part is `src/sync/merge.h`: the interleave, the trim, the choice of model and effort, the words of the pass's
  prompt and of the opening, and the state machine `Run` (waiting, compacting, done, failed).
- Every entry the store keeps carries the time it was stored (`Entry.at_ms`, docs/formats.md "An entry's time"); an
  entry from before that time existed takes the time of the entry above it in its own session.
- A server that restarts mid-merge takes it up again from the bubble, which names the sessions: those archived stay
  archived, and a pass that was running is started again, once.
- `models/Merge.tla` is the specification: nothing busy is archived (`NothingKilled`), the pass reads every session
  (`CompactAfterAll`), one pass (`OnePass`), none for /close all (`NoPassForCloseAll`), and a failure gives every session
  back (`FailedRestored`); each has a reversed witness (`models/witnesses/WMerge*.cfg`), and `tests/sync/merge_walk.cpp`
  writes traces of `Run` that TLC checks against it (`models/MergeTrace.tla`). Unit tests: `tests/sync/merge_test.cpp`.
