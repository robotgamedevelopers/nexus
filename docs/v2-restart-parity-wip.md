# v2-restart-parity

Product change on `johnny/v2-restart-parity`, parent `origin/v2` `e78f32ba9`.

`/restart` is the person's `/stop` path itself (`blank_slate` in `app/drivers/sessions.cpp`), then a fresh driver (`app/drivers/restart.cpp`). Same code, not a copy. It is never refused, never waits for an open turn, and asks no confirmation. Mid-turn it stops the work and ends the driver with its child agents. The turn is cut in the session: "This turn was ended by the restart: its driver was ended with its child agents before the turn's end."

The answer tail follows current `origin/main` (`ce84b33be`, fetched in this worktree), not the frozen fixture. `origin/main` `66e16fe0991b2c542810d23d62023fc56bfe3953` sets `kStopHoldsPeerMail`. The line is: "As /stop does, this clears queued person prompts and self-wakes. Peer mail stays held." The person's `/restart` does not clear that stop, so held peer mail stays until the person's next prompt.

An admin restart (`restart_driver` with person false) of an AI the person already stopped appends origin/main `5428802e3915c49998b612d80d2798226a5b1538` `Drivers::adminRestart`: "The person had stopped NAME, so it stays stopped until the person prompts it." Another's restart also keeps a sign-in hold.

Words after `/restart` are the usage line, including "or /restart window to restart this window." (`scripts/views/workspace.star`).

`origin/main`'s own `/restart` in `policy/rules/client/window.star` is still the window only. The parity target for the person's command is the AI driver restart Glenn ruled, plus main where main and the frozen fixture differ (peer mail held).

## Parity rows

`tests/fixtures/v1-parity/restart/cases.jsonl`: 38 cases, 20 driven, 18 listed. The six that failed on amd-1 (answer-idle, answer-no-driver-yet, answer-mid-turn, two-sessions-only-this-ai, whitespace-around, words-after) are driven against the tail and the immediate end. `cut-at-stop-deadline` expects the cut line above; the 10 s wait is not the target.

Driven seams added for listed rows:

- `friend-note-person`, `friend-note-turn-written`, `admin-friend-note`: friend notes after the restart must not say the message was dropped.
- `hold-reason-stopped`: `bus.status` while the person has stopped the AI is the STOPPED receipt.
- `admin-keeps-stop`, `admin-keeps-sign-in`: `restart_driver(session, person=false)`.

## No v2 seam (18)

- `person-restart-ends-stop`: clearing the stop inside the person's `/restart` would send held peer mail before the next person prompt and break `peer-mail-held-in-queue`. `/restart` is the stop path (`66e16fe09`, `opensByItself`). The frozen `stopped_after: false` cannot pass on current main.
- `stale-composed-before`: v2 has no stop generation and no refusal "The AI was stopped. This earlier request was not sent."
- `no-session`: there is no `nexus-server restart-ai` CLI. `restart_driver` needs a session id.
- `not-in-ais`, `busy-then-failed`, `multi-failed`: drivers do not read `ais.json`, so there is no "it is not in ais.json" start failure.
- `server-stopping`: restart has no draining-server gate.
- `cannot-start-whys`: there is no `restartCannotStart` precedence list, and the compare has no `whys` key.
- `owed-start-dropped`: no transcript of that shape, and no `whys_extra` key.
- `session-gone`: `not_found` is "unknown session: ...", not "This session is gone: there is nothing to restart."
- `no-drivers`: `UnifiedServerEngine` always has drivers.
- `who-last-end`: `BusEngine::who` has no "ended by the person's restart" field.
- `cli-up`, `cli-start-failed`, `cli-wait-limit`, `cli-usage`, `cli-bad-name`: no v2 CLI or control verb for `restart-ai`. `cli-up`'s frozen stdout tail is updated to the peer-mail sentence so it does not keep the old wording; it stays undriven.
- `window-own`: the client window op. `words-after` already shows that "/restart window" does not restart the AI. The fixture says it is not a v2 parity target as `/restart`.

Bench: fleet Linux amd-1 only. `ctest --no-tests=error -V -R '^v1_parity_restart$'`.
