# v1 parity fixture: PORTS row 14

Row: v1 1.0.21, PR #1005 (merge b6bb31133; commits c5f512338, a61c0a163, b39641323, 7bb1eccb3), baseline "before
baseline scope (v1.0.36)". Behaviour: the server writes nothing of its own into a conversation; a fresh harness for a
moved or switched session is logged, not shown. v2 home: `app/drivers/sessions.cpp`, A10 `app/sync/server_sync.cpp`.
Done check: a session switch shows no server-authored transcript row and one log line.

Source of truth: release v1.0.80 (`6f6b54693`); lines at main `01058c7a` (v1.0.73), read offline with
`git show 01058c7a:<path>`, where the cited code is the same. All data is synthetic
(AI `ada`, dirs `/w` `/v`, accounts `acct-one` `acct-two`, session id 1).

`cases.txt` holds 11 cases (6 driven by `tests/behaviour/v1-parity/row-14/row14_test.cpp`, 5 recorded for the owner
of their v2 home). Its header documents the keys.

| case | v1 behaviour | v1 lines (01058c7a; the same at v1.0.80) |
|---|---|---|
| move_after_turn | idle session moved `/w` -> `/v` after a turn: no transcript row; one log line `nexus-server: session 1: turn cut short: ada now works in /v, and the conversation so far was held in /w, where it cannot be resumed from here: ada starts afresh, given a summary of it with the next prompt. [session-fresh: the harness session cannot be resumed here]`; harness session dropped (not resumed) | src/server/supervisor.cpp:2164-2197 (logOnly 2195); src/server/drivers.cpp:2138-2152, 452-457; src/server/driver_messages.cpp:120; tests/server/supervisor_test.cpp:1230-1271 |
| account_switch_after_turn | same, account switched in the same dir; log text `The previous harness session belongs to a different account. ada starts afresh, ...` | supervisor.cpp:2176-2197; supervisor_test.cpp:1273-1279 |
| move_before_any_turn | no harness session yet: nothing shown, nothing logged | supervisor.cpp:2179-2182 |
| move_to_same_dir | same dir: nothing changes, nothing logged, session kept | supervisor_test.cpp:1246-1248 |
| name_set_is_silent | `/name Physics`: no transcript row at all | src/sync/hub.cpp:2570-2573, 2588-2596; tests/sync/sync_test.cpp:3303-3311 |
| stop_writes_no_stopped_row | a stopped turn: no "Stopped." row; log `nexus-server: session 1: turn stopped` | supervisor.cpp:730-736, 1541; drivers.cpp:2147; models/LoopPass.tla |
| close_and_archive_are_logged (not driven) | `session 7 (ada): archived; ...` / `closed; ...` | hub.cpp:741-742, 2856-2858 |
| compact_is_logged (not driven) | `compacted by the person's /compact` | hub.cpp:2680 |
| goal_refused_is_logged (not driven) | `goal command refused by the harness: <cause>`; AI told next turn | hub.cpp:2913 |
| no_steer_is_logged (not driven) | `ada's driver does not take a message into a turn that runs ...` | supervisor.cpp:1810-1813 |
| background_work_ended_is_logged (not driven) | `driver <pid> ended: ...`, no bubble; AI told at next prompt | drivers.cpp:501-520 |

Left out on purpose:
- Every sign-in, login-renewal and secret-request line #1005 also moved to the log (hub.cpp signInEnrolled,
  server.cpp renewLogins, src/sync/secrets.cpp): credentials, out of scope for this card.
- The "no longer admin, so the turn ... was stopped" line (supervisor.cpp:480-489): roster/identity, out of scope.
- A bare `/name`: silent in #1005, but by 1.0.73 it answers `**Name**\n<name>` to the person's own ask
  (sync_test.cpp:3313-3324); the session-name card owns it.
- The window-side captions of 7bb1eccb3 (frame_host): not a server line; v2 window, not this row's home.

Log matching: v2's drivers layer logs to stderr with its own prefix (`nexus drivers[<id>]: `), so the test matches
v1's words inside a line, not the whole line; `v1_log_line` keeps v1's exact line for reference.

## Expected on v2 at 2542e007f (read from source, not run)

- move_after_turn: FAIL. No transcript row (v2 `stop_for_wall_change` writes none: matches), but no log line
  (v2 logs nothing on a wall-input restart) and `vendor_session_id` is kept, so the restarted driver resumes the old
  harness session in the new directory (`lopts.resume_session`, sessions.cpp:713).
- account_switch_after_turn: FAIL, the same two checks.
- move_before_any_turn, move_to_same_dir: PASS.
- name_set_is_silent: FAIL. `submit_user_command` appends a Notice `Executed `/name Physics`` (sessions.cpp:2001-2005).
- stop_writes_no_stopped_row: FAIL on the log only: v2 writes no "Stopped." row (matches) but logs no `turn stopped`.
