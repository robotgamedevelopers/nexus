# v1 parity fixture: /restart

Card `restart`. Feature: `/restart` is the person's `/stop` of the tab's AI (the same `blank_slate`), then a fresh driver.
It is never refused and never asks. It says in the session what it did. A person's `/restart` then ends that stop
(`end_stop_by_person`), so the AI is ready and waiting mail from other AIs goes to the fresh driver. Mid-turn, the
driver and its child agents end in the restart. The turn is cut with: "This turn was ended by the restart: its driver
was ended with its child agents before the turn's end."

`cases.jsonl` is the generator's record, one case per line: 36 cases, 16 driven by
`tests/behaviour/v1-parity/restart/restart_parity_test.cpp`, 20 listed (not driven). Listed cases are never counted as
passed. Fields:

- `id`: the case.
- `driven`: true when the behaviour test drives it on v2 today; false when it stays listed (see below).
- `setup`: the scenario (the test's name for it, or a plain name for a listed one).
- `input`: what the person types (or the CLI/MCP call, for listed cases).
- `expect`: the generator's outputs. Strings are exact unless the key says `prefix`, `contains` or `suffix`. `{id}` is
  the sender's message id; `{why}` and `{sent}` are named in the case's note.
- `source`: where each fact comes from, `<ref> <path>:<lines>`.
- `note`: what the case shows.

All names and ids are invented (AIs `wren` and `ivy`, sessions 7 and 9, message ids). Nothing here is real data.

## Which v1

Two references, and why:

- `main@01058c7a` (v1.0.73, the v1 freeze the v2 sync took). Its `/stop` blank slate (`src/server/supervisor.cpp:1064`
  `Supervisor::blankSlate`, `src/sync/hub.cpp:5993` `Hub::blankSlate`) and its ended-work notice
  (`src/server/supervisor.cpp:2818-2828` `endedWorkBlock`, `:1841-1859`) are the parts `/restart` reuses, and are
  cited from main.
- `rowan/restart-on-1903@ede2c0499` (on main `c51d389de`). Main's own `/restart` is the window's restart only
  (`main policy/rules/client/window.star:1363-1366`, `policy/rules/config.json:646`). Glenn ruled on 2026-12-11 and
  2026-12-12 that `/restart` restarts the tab's AI ("Restart should restart. It takes priority.", "Just. Restart.",
  "you should probably implicitly /stop before you restart", "both should clear everything"; "restart is only meant
  to restart that AI that is driving the session"). That work (1.0.70's `7ec1093df`, then `fb9cbb796`, `49a5cbbf5`,
  `62b6a5e85`, `b95fa9c23`) never reached main; the branch above carries it all, ported onto main with #1903's stop
  generation. Its user-visible behaviour is the parity target, so the cases cite it. Main's window-only `/restart`
  is recorded as case `window-own`, not as a target. v2 has no `/restart window`.

`peer-mail-held-in-queue` and `peer-mail-held-delivery` are `/stop` rows. #2074 keeps peer mail held on `/stop`.
The person's next prompt runs first, then the original peer prompt once. A person's `/restart` is
`person-restart-ends-stop`: the stop ends, and the answer says the AI is ready.

## What the AI is told

- At the restart itself: nothing. The answer ("Restarting wren's driver: ...") is the person's, shown in the session
  as the command's answer, never a prompt.
- At its next prompt: one ended-work notice, ahead of everything else, saying what of its old driver's background work
  ended (`ai-told-ended-work`). The fresh driver resumes the same harness conversation (`--resume`); the context is
  kept, as `/stop` keeps it.
- Nothing is sent to the fresh driver on its own for the turn the restart stopped (`answer-mid-turn`, `queue-cleared`:
  `no_send_after`). Waiting peer mail is the exception: ending the stop gives it to the fresh driver.
- On `/stop`, the sender sees `STOPPED` in the held delivery receipt. The message keeps its ID and the sender
  receives no instruction to resend it.

## Overrides

`overrides.jsonl`, beside `cases.jsonl`, is where v2's answer differs from the generator's record. The test overlays
each override's `expect` keys onto the case, reports `differ from v1: <id>: <reason>`, and says how many cases differ
from v1. Six answers use the reason "v2 wording, owner's ruling". Those sentences are v2's. Cite no main commit for
them. `words-after` uses "v2 has no /restart window": and expects "Use /restart on its own to restart this AI's driver."

`answer-mid-turn`'s override also expects the cut sentence above. `cut-at-stop-deadline` and
`cut-on-exit-while-stopping` were retired (removed from `cases.jsonl`, not renamed). The first duplicated
`answer-mid-turn` once `/restart` stopped waiting for an open turn. The second no longer tested an exit while a
restart waited, because a restart no longer waits.

## Driven

- The person's answers and the immediate end: `answer-idle`, `answer-no-driver-yet`, `answer-mid-turn`,
  `two-sessions-only-this-ai`, `whitespace-around`, `words-after`, `queue-cleared`, `never-refused-twice`,
  `person-lifts-sign-in-hold`, `ai-told-ended-work`.
- `/stop` keeps peer mail held: `peer-mail-held-in-queue`, `peer-mail-held-delivery`.
- Friend notes after a restart must not say the mail was dropped: `friend-note-person`, `friend-note-turn-written`.
- The STOPPED delivery string while the person has stopped the AI: `hold-reason-stopped`.
- A person's `/restart` ends the stop: `person-restart-ends-stop`.

## Listed, not driven

### Not on main

Eleven of these come from the unmerged branch `restart-on-1903`, not from main:

- `stale-composed-before`: v2 has no stop generation and no refusal "The AI was stopped. This earlier request was not sent."
- `no-session`: there is no `nexus-server restart-ai` CLI. `restart_driver` needs a session id.
- `not-in-ais`, `busy-then-failed`, `multi-failed`: drivers do not read `ais.json`, so there is no "it is not in ais.json" start failure.
- `server-stopping`: restart has no draining-server gate.
- `cannot-start-whys`: there is no `restartCannotStart` precedence list, and the compare has no `whys` key.
- `owed-start-dropped`: no transcript of that shape, and no `whys_extra` key.
- `session-gone`: `not_found` is "unknown session: ...", not "This session is gone: there is nothing to restart."
- `no-drivers`: `UnifiedServerEngine` always has drivers.
- `who-last-end`: `BusEngine::who` has no "ended by the person's restart" field.

The CLI rows are not on main either. v2 has no CLI or control verb for `restart-ai`:

- `cli-up`, `cli-start-failed`, `cli-wait-limit`, `cli-usage`, `cli-bad-name`.

### On main, not a v2 /restart target

- `window-own`: on main, the window's restart, not a v2 `/restart` target. `words-after` shows that extra words do not restart the AI. v2 has no `/restart window`.

### No admin restart verb in v2

Nothing in v2 calls `restart_driver` with person false. These stay listed:

- `admin-keeps-stop`, `admin-keeps-sign-in`, `admin-friend-note`.
