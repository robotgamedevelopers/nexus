# v1 parity fixture: /restart

Card `restart`. Feature: `/restart` is the person's `/stop` of the tab's AI (the same code), then a fresh driver;
never refused, never asks; it says in the session what it did; the AI is told what ended, and senders can see why their mail waits.

`cases.jsonl`: one case per line, 38 cases, 20 driven by
`tests/behaviour/v1-parity/restart/restart_parity_test.cpp`, 18 listed (fixture only). Fields:

- `id`: the case.
- `driven`: true when the behaviour test drives it on v2 today; false when v2 has no seam to set the case up yet
  (see below). Listed cases are never counted as passed.
- `setup`: the scenario (the test's name for it, or a plain name for a listed one).
- `input`: what the person types (or the CLI/MCP call, for listed cases).
- `expect`: v1's outputs. Strings are exact unless the key says `prefix`, `contains` or `suffix`. `{id}` is the
  sender's message id; `{why}` and `{sent}` are named in the case's note.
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
  to restart that AI that is driving the session"), and the window's own became `/restart window`. That work
  (1.0.70's `7ec1093df`, then `fb9cbb796`, `49a5cbbf5`, `62b6a5e85`, `b95fa9c23`) never reached main; the branch
  above carries it all, ported onto main with #1903's stop generation. Its user-visible behaviour is the parity
  target, so the cases cite it. Main's window-only `/restart` is recorded as case `window-own`, not as a target.

The peer-mail cases follow the later decision in #2074. Main keeps
`kStopHoldsPeerMail = true`. A restart discards the person's queued work, preserves waiting
peer mail and starts no turn on its own. The person's next prompt runs first.
The driver case checks the two sends in order. The bus case checks the original receipt
again after an hour on the manual clock. `{sent}` is the original send time in UTC.

## What the AI is told

- At the restart itself: nothing. The answer ("Restarting wren's driver: ...") is the person's, shown in the session
  as the command's answer, never a prompt.
- At its next prompt: one ended-work notice, ahead of everything else, saying what of its old driver's background work
  ended (`ai-told-ended-work`). The fresh driver resumes the same harness conversation (`--resume`); the context is
  kept, as `/stop` keeps it.
- Nothing is sent to the fresh driver on its own: no "Please continue" for the turn the restart stopped
  (`answer-mid-turn`, `queue-cleared`: `no_send_after`).
- The sender sees `STOPPED` in the held delivery receipt. The message keeps its ID
  and the sender receives no instruction to resend it.

## Driven on a v2 seam since this branch

- Friend notes after a restart must not say the mail was dropped: `friend-note-person`,
  `friend-note-turn-written`, `admin-friend-note` (the last is `restart_driver` with person false).
- The STOPPED delivery string while the person has stopped the AI: `hold-reason-stopped`.
- An admin restart (`restart_driver`, person false) keeps a stop the person already made, and keeps a
  sign-in hold: `admin-keeps-stop`, `admin-keeps-sign-in`. The kept-stop sentence is origin/main
  `5428802e3` `Drivers::adminRestart`, not the frozen suffix.

The answer tail on the driven rows is origin/main `66e16fe09` (`kStopHoldsPeerMail`): queued person prompts
and self-wakes are cleared, and peer mail stays held. Mid-turn, the driver ends in the restart. Glenn:
`/restart` never waits for an open turn.

## Listed, not driven: no v2 seam

Why each one stays listed is in `docs/v2-restart-parity-wip.md`.

- `person-restart-ends-stop`, `stale-composed-before`.
- `not-in-ais`, `busy-then-failed`, `multi-failed`, `server-stopping`, `cannot-start-whys`,
  `owed-start-dropped`.
- `no-session`, `cli-up`, `cli-start-failed`, `cli-wait-limit`, `cli-usage`, `cli-bad-name`.
- `session-gone`, `no-drivers`, `who-last-end`, `window-own`.
