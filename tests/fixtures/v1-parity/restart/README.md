# v1 parity fixture: /restart

Card `restart`. `/restart` is the person's `/stop` of the tab's AI (the same `blank_slate`), then a fresh driver on the same vendor session. It is never refused and never asks. It says in the session what it did. A person's `/restart` then ends that stop (`end_stop_by_person`), and only after every fresh driver has started, so the AI is ready and waiting mail from other AIs goes to the fresh driver. A start that fails leaves every session stopped. Mid-turn, the driver and its child agents end in the restart. The turn is cut with: "This turn was ended by the restart: its driver was ended with its child agents before the turn's end."

`cases.jsonl` is the generator's record, one case per line: 38 cases, 18 driven by `tests/behaviour/v1-parity/restart/restart_parity_test.cpp`, 20 listed (not driven). Listed cases are never counted as passed. Fields:

- `id`: the case.
- `driven`: true when the behaviour test drives it on v2 today; false when it stays listed (see below).
- `setup`: the scenario (the test's name for it, or a plain name for a listed one).
- `input`: what the person types (or the CLI/MCP call, for listed cases).
- `expect`: the generator's outputs. Strings are exact unless the key says `prefix`, `contains` or `suffix`. `{id}` is the sender's message id; `{sent}` is the clock time the message was sent.
- `source`: where each fact comes from, `<ref> <path>:<lines>`.
- `note`: what the case shows.

All names and ids are invented (AIs `wren` and `ivy`). Nothing here is real data.

## Which v1

Two references, and why:

- `main@01058c7a` (v1.0.73, the v1 freeze the v2 sync took). Its `/stop` blank slate (`src/server/supervisor.cpp:1064` `Supervisor::blankSlate`, `src/sync/hub.cpp:5993` `Hub::blankSlate`) and its ended-work notice (`src/server/supervisor.cpp:2818-2828` `endedWorkBlock`, `:1841-1859`) are the parts `/restart` reuses, and are cited from main.
- `rowan/restart-on-1903@ede2c0499` (on main `c51d389de`). That branch is where the person's restart of an AI's driver was built. It never merged.

On main today, a `/restart` typed in an AI's tab restarts the window only (`policy/rules/client/window.star`, the window command). It does not restart the AI's driver. This fixture's driven rows implement the owner's ruling of 2026-12-11 ("Restart should restart", "you should probably implicitly /stop before you restart"), not v1's current behaviour on main. Main's window-only `/restart` is recorded as case `window-own`, not as a target. v2 has no `/restart window`.

The admin's restart of another AI does exist on main (`nexus_bus_status` action `restart`, `Drivers::adminRestart`). v2 has no such verb yet. That is a real gap under roadmap row 1.6, which is why `admin-keeps-stop`, `admin-keeps-sign-in` and `admin-friend-note` stay listed.

## What the AI is told

- At the restart itself: nothing. The answer ("Restarting wren's driver: ...") is the person's, shown in the session as the command's answer, never a prompt.
- At its next prompt: one ended-work notice, ahead of everything else, saying what of its old driver's background work ended (`ai-told-ended-work`). The fresh driver resumes the same harness conversation (`--resume`); the context is kept.
- Nothing is sent to the fresh driver on its own for the turn the restart stopped (`answer-mid-turn`, `queue-cleared`: `no_send_after`). Waiting peer mail is the exception: ending the stop gives it to the fresh driver exactly once.
- v2's `/restart` sentence leaves out timers and declarations. v2's `/stop` does not yet release them: `SessionCursorEngine::blank_slate` has no production caller. That is roadmap row 2.9.

## Overrides

`overrides.json`, beside `cases.jsonl`, is the shared shape from `tests/behaviour/v1-parity/common/overrides.h`: `about`, then `overrides` of `{case, reason, patch}`. A missing file means no overrides. The test applies each patch, prints `v1_parity_restart: named difference: <case>: <reason>`, and summarizes `v1_parity_restart: N cases, D named differences, F failed`.

- Five answer rows (`answer-idle`, `answer-no-driver-yet`, `answer-mid-turn`, `two-sessions-only-this-ai`, `whitespace-around`): the sentence leaves out timers and declarations because v2's `/stop` does not yet release them (`SessionCursorEngine::blank_slate` has no production caller), roadmap row 2.9. `answer-mid-turn` also expects the immediate cut sentence.
- `words-after`: v2 has no `/restart window`. The answer is "Use /restart on its own to restart this AI's driver."
- `cut-at-stop-deadline` and `cut-on-exit-while-stopping`: no stopping window exists in v2; `/restart` never waits. Both cut with the immediate sentence above.
- `peer-mail-held-in-queue` and `peer-mail-held-delivery`: their input is `/restart`, as recorded. A person's `/restart` leaves the AI ready, so held mail goes to the fresh driver (owner's ruling of 2026-12-11).
- `friend-note-person`: after a `/stop`, mail held on the bus and in the driver queue is given to the fresh driver exactly once (owner's ruling of 2026-12-11).

## Driven

- The person's answers and the immediate end: `answer-idle`, `answer-no-driver-yet`, `answer-mid-turn`, `cut-at-stop-deadline`, `cut-on-exit-while-stopping`, `two-sessions-only-this-ai`, `whitespace-around`, `words-after`, `queue-cleared`, `never-refused-twice`, `person-lifts-sign-in-hold`, `ai-told-ended-work`.
- Held peer mail goes to the fresh driver: `peer-mail-held-in-queue`, `peer-mail-held-delivery`, `friend-note-person`, `friend-note-turn-written`.
- The STOPPED delivery string while the person has stopped the AI: `hold-reason-stopped`.
- A person's `/restart` ends the stop: `person-restart-ends-stop`.

## Listed, not driven

### Not on main

These come from the unmerged branch `restart-on-1903`, not from main's current `/restart`:

- `stale-composed-before`: v2 has no stop generation and no refusal "The AI was stopped. This earlier request was not sent."
- `no-session`: there is no `nexus-server restart-ai` CLI. `restart_driver` needs a session id.
- `not-in-ais`, `busy-then-failed`, `multi-failed`: drivers do not read `ais.json`, so there is no "it is not in ais.json" start failure.
- `server-stopping`: restart has no draining-server gate.
- `cannot-start-whys`: there is no `restartCannotStart` precedence list, and the compare has no `whys` key.
- `owed-start-dropped`: no transcript of that shape, and no `whys_extra` key.
- `session-gone`: `not_found` is "unknown session: ...", not "This session is gone: there is nothing to restart."
- `no-drivers`: `UnifiedServerEngine` always has drivers.
- `who-last-end`: `BusEngine::who` has no "ended by the person's restart" field.
- `cli-up`, `cli-start-failed`, `cli-wait-limit`, `cli-usage`, `cli-bad-name`: v2 has no CLI or control verb for `restart-ai`.

### On main, not a v2 /restart target

- `window-own`: on main, `/restart` in an AI's tab restarts the window only. `words-after` shows that extra words do not restart the AI. v2 has no `/restart window`.

### Roadmap row 1.6

The admin's restart of another AI is on main (`nexus_bus_status` restart, `Drivers::adminRestart`). v2 has no admin restart verb yet, so these three rows are a real gap under roadmap row 1.6, not a behaviour that is absent from main:

- `admin-keeps-stop`, `admin-keeps-sign-in`, `admin-friend-note`.
