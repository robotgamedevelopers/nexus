# v1 parity fixture: PORTS row 17

Row 17 of PORTS.md (v1.0.22, v1.0.20; PRs #1033, #973): `/agents` lists the agents at work in a session by model and
effort, and after a person's `/account` switch the AI is told to go on. The answers are release v1.0.80's
(`6f6b54693`). Every source line below is on main `01058c7a` (v1.0.73), read with `git show 01058c7a:<path>`, and
says the same at v1.0.80. All names, accounts and paths are invented.

## agents-cases.json: `/agents`

From #1033 (merge `4594785b7`). The person's `/agents` is a server command, answered as one notice and never handed
to the AI (`policy/rules/server/conversation.star:158,171-172`; `policy/rules/client/window.star` `_COMMANDS`
`"/agents": ("server", False)`, help row `"/agents"` / `"Show agents"` in "Model and account" after `/usage`).

The agents counted are the knight rider bar's: the AI's own turn while it runs, with the session's model and effort,
then each child as its driver's `child-agents` line reported it, a child past the reported models being unknown
(`src/sync/hub.cpp:2426-2546`). The answer (`conversation.star:73-146`):

- nothing at work: the one line `No agents at work` (`:83`, `:108`);
- else a Markdown table: header `| Model | Agents | <effort columns> |`, alignment `|:--|:-:|` plus `:-:` per column;
- a row per model, its name shortened (`claude-opus-5-5` is `Opus 5.5`, `[1m]` and an 8-digit date dropped; other
  names kept: `_short_model`, `:87-97`) and Markdown-escaped (`_text`, `:5-8`); unknown is `—` (U+2014);
- rows by most agents first, then by name (`:136`);
- effort columns only when some effort is known, in the order none, minimal, low, medium, high, xhigh, max, then others
  sorted, then `—` last for the unknown (`:85`, `:129-135`); a cell is blank for none;
- a Total row: `**Total**`, the count as `==**N**==` (a highlighted cell), each column's total bold, blank for 0
  (`:141-143`).

Case inputs: `session` (the session's model and effort), `turn_open` (its own turn runs), `children` (`count` and
`runs` of `[model, effort, n]` in order; positions past the runs are unreported). `expected` is v1's exact text.
`gen_agents_cases.py` makes the file by running v1's own `_text` and `_agents_table` (Python-compatible Starlark) on
those inputs, and checks the three cases v1's `tests/sync/sync_test.cpp:1013-1036` holds against v1's literals. The two
catalog cases (`sync_test.cpp:1037-1086`, Muse and Antigravity with a model catalog, 1024+ children) are v1's literals
only; `v2_drivable: false` since v1 picks their parent's model and effort by harness from the catalog
(`hub.cpp:2445-2537`).

## switch-cases.json: the post-switch prompt

From #973 (`04d96d4de`). After a person's switch of a session's account (`Hub::set` marks it switched,
`src/sync/hub.cpp:3150-3183`), the AI is sent `Switched to another account. Please continue`
(`src/server/supervisor.h:107` `kSwitchedPrompt`) first, as a system prompt by `putFirst`, shown as nobody's entry
(`supervisor.h:103-113`; `src/server/supervisor.cpp:683-690`), only when no turn is open, no continuation is owed,
nothing waits, the server is not stopping and the AI is present. Never for a change of model or effort, a refused
switch, the same account, or the server's own rotation (`src/sync/hub.h:349-352`). One server prompt is enough: it
never stacks with `kInterruptedPrompt` (`isServerPrompt`, `supervisor.h:111-113`). Cases are v1's
`tests/server/supervisor_test.cpp:4119-4223` (`testAccountSwitched`) plus the hub's guards; `sent` lists what the AI
is sent. Cases with `v2_drivable: false` name in `v2_note` the v1 state v2's coordinator has no counterpart for.
