# v1 parity fixture: PORTS row 35, slash commands

PORTS row 35 (v1 1.0.20, 1.0.22, 1.0.24-1.0.26): `/account <email>` is the only account switch (`/select`, `/switch`,
`/login` answer "Use /account"); `/model`, `/effort`, `/account` change only their session; `/help` (no hotkey);
submitted commands recalled in history; the first Command-Enter with queued input wakes a busy AI.
v2 home: S3 one command table (roadmap `v2-one-commands`) in `scripts/views`, A8. Done check: `/select x` refused with
the hint, `/model` in session 2 leaves session 1 unchanged, Up recalls the last command.

Every case is v1 release v1.0.80's (`6f6b54693`), the same as main `01058c7a`'s (`git show 01058c7a:<path>`), where
the lines are cited. Synthetic data only: invented AI names
(ada, bea), `example.test` addresses, invented origins. Nothing secret, credential or remote.

| PR | commit on main | what it set |
|----|----------------|-------------|
| #973 | 04d96d4de | `/account` replaces `/select`; help row "Switch account" |
| #1060 | 4a8f566c4 | `/account` the only account command: `/select`, `/switch`, `/login` answer "Use /account <email>." |
| #1035 | 922ffe959 | `/model`, `/effort`, `/account` change only the session they are typed in |
| #1046 | bfdf8ef6c | no hotkey opens help; `/help` does |
| #1056 | bd98d2ebf | submitted commands are in the Up/Down history, at their place |
| #1063 | e347466c2 | an empty Command-Enter with prompts queued wakes the AI (nudge + take_queue); Command-Enter with a queue is the full send |

## Files

- `prompt_key.json` (29 cases): v1 `policy/rules/client/window.star` `handle("prompt_key", state, config)`, lines
  1352-1470, with the shipped `hold_on_enter: true` (`policy/rules/config.json:110`). Input: the prompt state (key, text,
  busy, queued, held); output: the exact op list. Sources: `_REMOVED_COMMANDS` 118-119 and 1418-1419 (refusal wording,
  never sent); `_slash_command` 259-266 and 1353-1357 (every send key on a command is Enter); `_COMMANDS` 191-229 and
  `_NEXUS_COMMANDS` 232 (`/model`, `/effort` are server commands, sent as text in every state, never held or queued);
  1361-1362 (`/help`, words after it too); 1435-1442 (empty Enter / Command-Enter: nudge, take_queue); 1457-1467 (full
  send, release, hold, send). Cross-checked against v1's own tests `tests/policy/window_commands.cpp` 106-113, 185, 188
  and `tests/policy/take_queue.cpp` 58-82.
- `help.json`: v1 `_COMMAND_HELP` rows (window.star 87, 88, 92, 98: "Switch model", "Set effort", "Switch account",
  "Show help"), the removed commands never listed (`window_commands.cpp` 207-208), and the chords that must not open
  help (window.star 402-404; `window_commands.cpp` 135-152).
- `history.json`: v1 `src/prompt_history.h` `promptHistoryOf` (35-46), `PromptCommands` (50-106: a command keeps its
  place by `{through, ahead}`; a `/goal` echo is folded into its command), `PromptHistory::key` (109-170: Up from the
  empty prompt starts at the newest, no wrap at the oldest, Down past the newest is the empty prompt). Cases from
  `tests/window/test_prompt_history.cpp` 498-527 (`submittedCommandStaysBetweenMessages`) and 556-572
  (`commandsKeepTheirPlaceAcrossQueueDelivery`), and AGENTS.md 154.
- `session_settings.json`: three sessions (two of ada, one of bea); `/model`, `/effort` typed in one leave the others
  as they were and print nothing in the transcript. From `tests/sync/sync_test.cpp` `settings_are_the_sessions_own`
  (896-960, PR #1035) and `model_command_forms` (1310-1399: two-word `/model <model> <effort>`, effort cleared for a
  model with none, nothing printed when taken); AGENTS.md 166-167. Model names are those of v1's test catalog.

## Left out, on purpose

- The `/account <email>` switch itself (its picker, sign-in, the driver told to go on on the new account) and the
  per-session `/account` case of `settings_are_the_sessions_own`: in v2 a session's account is its sign-in home
  (`SessionConfig::account`/`account_home`), credential handling, outside this card (rule: no secrets, credentials or
  roster/identity). Only the refusal hint naming `/account` and its help row are here.
- `secretDialogSubmissionStaysOutOfHistory` (#1056): about the secret-entry field; out of scope for the same reason.
- v1's catalog validation of `/model` (the "Unknown model" refusal): v2's session manager takes no catalog in a test.

## The test

`tests/behaviour/v1-parity/row-35/`: `row35_views_test.cpp` drives `scripts/views` through `ViewsHost` (the command table
expected at `scripts/views/commands.star`, functions `prompt_key`, `command_help_rows`, `prompt_history`,
`prompt_history_step`, named after v1's; the binding is one block of constants at the top of the test), and
`workspace.star dispatch_key` for the no-help-chord cases. `row35_sessions_test.cpp` drives
`DriverSessionManager::submit_user_command` (app/drivers, A8) with an in-memory store and a mock process host.
