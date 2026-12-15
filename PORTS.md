# v1 changes since the split that v2 must port

Scope: `main` from the split point `bb73e4f9` (v1.0.17) to `01058c7a` (v1.0.73), against `v2` at `ab213fd2`. The merge in
progress carries these v1 changes into v2's legacy tree (`src/`, `drivers/`, `policy/`, `tools/`) unchanged, so each
behaviour change needs its own port into v2's code (`app/`, `game/`, `core/`).

Baseline: this list starts from the v2-v1 parity baseline on branch `aurora/f04-v2-v1-parity`, head
`d8135cb6361a369614202e2ddda6b58953c780de` (`docs/v2-v1-parity.md`: table rows 1–53 for v1.0.36–1.0.52, then an
appendix for v1.0.53–1.0.64 and v1.0.65–1.0.73). Each row's `parity row` column cites the baseline:
- "Row N": a table row.
- "App. 53–64" / "App. 65–73": the appendix sections, with their verdicts and carrier ids.
- "Header note": the baseline's introduction.
- "before baseline scope": v1.0.18–1.0.35; the baseline covers v1.0.36 on.
- "outside baseline (pre-split)": v1 surfaces at v1.0.17.
- "not in baseline": a change since the split that the baseline omits.

Where a baseline claim did not hold against git or v2 code, the row says "disputed" and the claim is listed under
"Discrepancies with the baseline".

Method: I listed the 324 first-parent commits in `bb73e4f9..01058c7a`. Fifty-five of them change the version in
`CMakeLists.txt`; each was given the release it shipped in by reading that file at every first-parent commit. Every
release merge from v1.0.65 to v1.0.73 is a one-line version bump, so the behaviour lives in the first-parent PRs between
them. That is 82 non-bump commits after `2d733ad9` (v1.0.64), and I read each one's message and `git show --stat` /
branch log. For the 187 non-bump commits before v1.0.64, each PR number was searched in `ab213fd2`'s
`docs/roadmap.sexp`, `docs/v2-v1-parity.md`, `docs/design/nexus-2-layers.md`, and every `#NNNN` in v2's `docs/`,
`app/`, `game/` and `core/`. Each behaviour needing a port was then searched for in v2's non-test code at `ab213fd2`
and in `docs/ui-spec/`. "Release" means the `CMakeLists.txt` version the change first shipped in. For the
v1.0.27–v1.0.35 bundles, that version differs from the branch name; git's value is used.

Counts:
- 71 port rows.
  - 39 cite a baseline row or appendix entry.
  - 4 were added in this reconciliation: rows 18, 47 and 55 from the baseline, and row 67 for the Prax pins.
  - 8 rows are pre-split v1 surfaces (v1.0.17) that v2 does not serve yet; they are included because daily use
    depends on them.
  - 5 rows (27, 29, 50, 54, 60) restate something a roadmap row already carries, where the v2 code is missing or the
    row is out of date.
- 10 PR numbers are already covered in v2 code, 118 are carried by a v2 roadmap row (111 by number, 7 more by name),
  and 80 PR numbers plus 11 commits need no port.
- 9 discrepancies with the baseline, listed at the end.
- By area:

| Area | Rows |
|---|---|
| drivers | 18 |
| bus/board/timers | 11 |
| window/client | 18 |
| server/engine | 8 |
| policy/config | 2 |
| tools (nova-*) | 5 |
| platforms | 5 |
| security | 4 |

Layer names (A1–A13, S1–S9) are from `docs/design/nexus-2-layers.md`.

A note on the v2 broker. `app/broker/mcp_server.cpp` serves `nexus_bus_send` and `nexus_bus_status` as bridges to the
nova-bus CLI, with a reduced schema:
- `nexus_bus_send` takes `to`, `subject`, `body` and `re`, but not `at`, `in`, `every` or `key`.
- `nexus_bus_status` takes only `who`, `pending` and `show`.

It does not serve these tools at all: `nexus_duty`, `nexus_ask_secret`, `nexus_asked`, `nexus_rough_edge`,
`nexus_source`, `nexus_ui` or `nexus_child_batch`. No code under `app/` or `game/` handles a slash command (`"/stop"`,
`"/restart"`, `"/merge"`, `"/load"`, `"/account"`, `"/agents"`, `"/close"`, `"/name"`: no matches). The UI spec describes
these behaviours, but no code implements them yet.

## Ports

### drivers (A8 `app/drivers/`, A7 broker where a tool is served)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 1 | 1.0.72 | #2044, #2045, #2046, #2051, #2054 | App. 65–73: MISSING (#2044, #2054); UNVERIFIED (#2045, #2046, #2051) | Grok `nexus_child_batch`: depth-1 child workers, no `timeoutSeconds` ceiling, workers' `session/new` built by the parent's constructor (name, env, dial fd), batch ledger survives a driver restart (finished keep results, running reported lost), cancels carry the real cause, no text during `grok_idle` | `app/drivers/adapters.cpp` (Grok), `app/broker/mcp_server.cpp` (tool), A6 `app/jobs/ledger.cpp` (batch ledger) | Serve `nexus_child_batch` to Grok turns and run its workers through the C++ Grok adapter with a persisted batch ledger | An `app/drivers/tests` case runs a 3-task batch, restarts the adapter mid-batch, and sees the finished results kept, the running tasks reported lost, worker `session/new` params identical to the parent's, and no `text` between turns |
| 2 | 1.0.72 | #1773 | App. 65–73: UNVERIFIED | Antigravity settings `ask` (not `deny`) `mcp(*)`, so agy 1.5.30+ asks nexus over ACP instead of refusing every nexus tool | `app/drivers/wall_spec.cpp` `render_antigravity_settings_json` (still denies `mcp(*)` at `ab213fd2`) | Move `mcp(*)` from `permissions.deny` to `permissions.ask` in the Antigravity settings | A `wall_spec` test asserts `deny` lacks `mcp(*)` and `ask` holds it; an agy fixture call to `nexus_project/project_shell` is allowed |
| 3 | 1.0.72 | #1900, #1841 | App. 65–73: UNVERIFIED | Claude: the resume fallback is retired once this process answers a turn; distinct AIs sharing one Claude project folder on one account are refused; project settings are checked before each launch | `app/drivers/adapters.cpp` (Claude), `app/drivers/wall_spec.cpp` (`--resume`) | Retire the Claude resume fallback after the first answered turn, and refuse shared project folders at launch | A test gives the adapter a stale `--resume` after an answered turn and gets no fallback, and two AIs on one account with one project folder are refused with the reason |
| 4 | 1.0.72 | #1745 | not in baseline | Grok and Muse terminal provider throttles stay out of automatic recovery; quota is told apart from capacity; each limit is logged once | `app/drivers/sessions.cpp`, `app/drivers/adapters.cpp` (throttle paths) | Classify the Grok and Muse throttle reports at the turn boundary as limits, never as harness failures to recover | Replaying the `throttle.json` fixture shapes through the adapters produces a usage-limit notice and zero recovery restarts |
| 5 | 1.0.72 | #1708 | App. 65–73: roadmap `t-fn-toolbox-loud` | A toolbox (MCP host) failure is reported while a harness call is still held, its cause shown in the tab; Codex startup is bounded on its own | `app/drivers/sessions.cpp`, A7 `app/broker/broker_main.cpp` | Surface a broker or toolbox failure to the turn at once, without waiting for the held harness call | A test kills the broker during a held call and sees the turn fail with the toolbox cause before the harness call returns |
| 6 | 1.0.72 | #1733 | App. 65–73: roadmap `t-v2-fable-catalog` (theme only) | Model catalog refresh triggers aligned across all five harnesses (session generation, driver format) | `app/drivers/adapters.cpp` (catalog) | Use one catalog-refresh rule for all five adapters | A `catalog_cases.json`-style table runs against all five adapters with identical refresh decisions |
| 7 | 1.0.72 | #1747 | App. 65–73: roadmap `t-fn-parity-images` | Muse image delivery on prompts, steers and MCP results, with one typed input shared by turns and steers | `app/drivers/adapters.cpp` (Muse `encode_steer`) | Encode Muse images once for prompt and steer, and pass MCP image results through | A test sends an image in a prompt, a steer and an MCP result to the Muse adapter, and each wire message carries the image |
| 8 | 1.0.72 | #1719 | App. 65–73: UNVERIFIED | Each staged Muse grant is checked once per sign-in attempt | A8 sign-in (`app/drivers/sessions.cpp`), A3 | Check a staged Muse grant once per attempt, never per poll | A sign-in walk with three polls shows one grant check |
| 9 | 1.0.72 | #2052 | App. 65–73: UNVERIFIED | A turn the driver's own code fails is reported as its exception (type, message, file:line), not as "harness failed to start"; the driver goes on to its next turn | `app/drivers/sessions.cpp` (turn error path) | Report an adapter-internal failure as "The driver failed the turn: <type>: <message> (at <file>:<line>)" and keep serving | A test injects an adapter exception and sees that text in the turn error and in `who`, then a second turn succeeds |
| 10 | 1.0.66 | #1313 | App. 65–73: UNVERIFIED | `who`: an unlabelled background shell says what it is and the program it runs | `app/drivers/adapters.cpp` (Claude child labels), `app/drivers/protocol.h` | Label unlabelled background shells with their program in the child-agents labels | A Claude fixture with an unlabelled `run_in_background` shell shows "background shell: <program>" in `who` |
| 11 | 1.0.23 | #1037 | before baseline scope (v1.0.36) | Grok: a prompt refused as "Internal error" on used-up billing is out of credits | `app/drivers/adapters.cpp` (Grok) | Map Grok's billing "Internal error" to out of credits | A Grok fixture with that refusal sets the red out-of-credits state, not a recovery |
| 12 | 1.0.21 | #1010 | before baseline scope (v1.0.36) | Grok's 20 KB MCP result cut, status punctuation and cuts, refused calls named, landed notes | `app/drivers/adapters.cpp`, A7 result cap (roadmap `v2-one-driver-twins`) | Apply the 20 KB Grok MCP result cap and name refused calls | A 30 KB tool result to Grok arrives cut at 20 KB with the cut marker; a refused call names the tool |
| 13 | 1.0.21 | #935 | before baseline scope (v1.0.36) | The restart notice is given only after a real restart, on every harness | `app/drivers/sessions.cpp` (RETURNED/restart text) | Give the restart notice only when the driver really restarted | Two turns without a restart carry no notice; a turn after a forced restart carries exactly one |
| 14 | 1.0.21 | #1005 | before baseline scope (v1.0.36) | The server writes nothing of its own into a conversation; a fresh harness for a moved or switched session is logged, not shown | `app/drivers/sessions.cpp`, A10 `app/sync/server_sync.cpp` | Route server-originated lines to the log, never into the transcript | A session switch test shows no server-authored transcript row and one log line |
| 15 | 1.0.25, 1.0.21, 1.0.72 | #1058, #1020, #1786, #1797 | App. 65–73: UNVERIFIED (#1786, #1797); rest before baseline scope (v1.0.36) | Sign-in: a selected account with no enrollment starts sign-in; a code not taken names its harness; an unclaimed sign-in waits for the login window before its deadline; deliberate picks are traced | A8 sign-in in `app/drivers/sessions.cpp`, A11 account card | Port the sign-in start and wait rules into the v2 account flow | A test with no window open sees the sign-in deadline start only after a window claims it, and an un-enrolled pick starts sign-in |
| 16 | 1.0.21 | #951, #948 | before baseline scope (v1.0.36) | Grok and Antigravity run walled whole by the sandbox on Linux; setup fetches and verifies the vendors' Linux programs | A5 `app/wall/linux.cpp`, `app/drivers/wall_spec.cpp`, setup | Launch the Grok and Antigravity harnesses inside the Linux wall with the dial fd | On a Linux bench a Grok turn's process tree is inside Landlock and a write outside its home is refused |
| 17 | 1.0.22, 1.0.20 | #1033, #973 | Row 31 (`/agents` model and effort); rest before baseline scope (v1.0.36) | `/agents` table of the children at work by model and effort; after a person's `/account` switch, the AI is told to go on | `app/drivers/adapters.cpp` (labels and models exist), S3 command, A11 table | Wire `/agents` and the post-switch "go on" prompt | `/agents` in a v2 window lists each child's model and effort, and a switch sends the continue prompt |
| 18 | 1.0.62 | #1217 | Row 25 (drift: v2 code still high) | Muse's `wonder` sub-agent runs `muse-wonder-1.0` at medium effort (was high) | `app/drivers/adapters.cpp` (the `wonder` role at line 930 returns `"high"` at `ab213fd2`); roadmap `t-v2-muse-fixes` | Change the `wonder` role default to medium | An adapters test asserts the `wonder` role resolves to `muse-wonder-1.0` at medium |

### bus/board/timers (A9 `app/bus/`, A6 `app/jobs/`, A7 broker surface)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 19 | 1.0.17 (at split) and 1.0.20 | pre-split; #972 | outside baseline (pre-split, v1.0.17) | Timed messages: `nexus_bus_send` `at`, `in`, `every` (5m–30d) and `key` replacing a pending one; `nexus_bus_status scheduled` and `cancel` | `app/broker/mcp_server.cpp` (schema lacks them), `app/bus/scheduler.cpp`, `app/jobs/timers.cpp` (engine exists) | Serve the timer fields and the scheduled/cancel actions natively over A9/A6, not through the nova-bus bridge | A broker test sets `in: 1m` with `key: x`, sets it again (replaces), lists it under `scheduled`, cancels it, and an `every` timer fires twice with one turn per fire |
| 20 | 1.0.17 (at split) | pre-split | outside baseline (pre-split, v1.0.17) | Board: `board`, `board all`, `board post` (shared, to an AI, private; attachments), `board read`, `board save`, `board take` (one winner) | `app/bus/bus.cpp` (BoardVisibility exists), `app/broker/mcp_server.cpp` | Serve the board actions from A9 records | A test posts a shared note with an attachment, two AIs race `board take`, exactly one wins, and `board save` never overwrites |
| 21 | 1.0.17 (at split) | pre-split | outside baseline (pre-split, v1.0.17) | `nexus_bus_status` `status` (text, taking), `notify`, `delivery`, `pending`, `name`, `start` (admin only) | `app/bus/presence.cpp`, `app/broker/mcp_server.cpp` | Serve every `nexus_bus_status` action natively | Each action has a broker test; `start` by a non-admin AI is refused, and `notify off: working` suppresses that kind |
| 22 | 1.0.17 (at split) | pre-split | outside baseline (pre-split, v1.0.17) | `nexus_duty`: on, available, off, set only by the AI; off holds mail durably and tells senders | `app/bus/types.h` (`Duty` enum exists), `app/bus/presence.cpp`, broker | Serve `nexus_duty` and hold mail while the AI is off | A message to an off-duty AI is held, its sender is told, and coming back on delivers it with the return summary |
| 23 | 1.0.69 | 23925d62, fa11243a, 72367005, 4415e1e6, 36629dbc (roadmap #1340, #1342) | not in baseline | "stopped" is the person's stop in `who` and in friend notes; the old kind splits into `turn-ended`, `session-broke`, `off-duty`; the `human` kind is removed; `notify` carries an old `stopped` setting once and refuses unknown names with the list | `app/bus/types.h` `NoteKind` (still `Stopped`, `Human`), `app/bus/presence.cpp` | Replace `Human`/`Stopped` with stopped, turn-ended, session-broke and off-duty, and migrate stored notify masks | A presence test: the person's stop reads "stopped" in `who`; a broken session sends `session-broke`, never `turn-ended`; `notify on: human` is refused with the kind list |
| 24 | 1.0.66 | #1316 | App. 65–73: MISSING | A lone overdue timed message says how late it is; each overdue says when it was set (`OVERDUE: due <t> (<late> ago; set <t>)`) | `app/bus/scheduler.cpp` | Add how-late and set-time to every overdue line, including a lone one | A scheduler test delivers one overdue message with "(N m ago; set <time>)" and no "[1 of 1]" |
| 25 | 1.0.72 | #1919, #2046 | App. 65–73: UNVERIFIED | A timed-out health check shows the AI unknown, never red; `who <name>` gives each tab's pip, since when and why (a 7th field on session lines) | `app/bus/presence.cpp`, `app/sync/session_cursor.cpp`, broker `who` | Report each tab's pip with since/why in `who <name>`, and treat a health timeout as unknown | A test times out a health probe and sees no red; `who rowan` lines carry pip, since and why |
| 26 | 1.0.22 | #1012 | before baseline scope (v1.0.36) | A cut turn's message is returned with one RETURNED mark naming its sender; the return notice waits for the sender's conversation | `app/bus/bus.cpp`, `app/drivers/sessions.cpp` (RETURNED text exists) | Name the sender on RETURNED and route the notice to the sender's conversation | A crash mid-turn returns the message once, and the notice lands in the sender's own conversation |
| 27 | 1.0.50 (part), 1.0.60 | #1134, #1213 | Rows 49–51 (`t-v2-tab-addressing`); App. 53–64 `v2-v1-session-model-effort` | `show sessions` and tab addresses `nexus-<ai>-<id>` / `nexus-<ai>-*`, with each tab's model and effort | `app/bus/addressing.cpp` (own `<ai>.<id>` forms only) | Already roadmap `t-v2-tab-addressing`, `t-v2-session-model-effort` (todo); kept here because daily peer talk depends on them | `show sessions` pages 32 tabs and a send to `nexus-<ai>-*` reaches every open tab of that AI except the sender |
| 28 | 1.0.17 (at split) | pre-split | outside baseline (pre-split, v1.0.17) | `nexus_asked` (scheduled questions round), `nexus_rough_edge` (durable, receipted, told when fixed), `nexus_source` (read the running build's source) | A7 broker, A2 records, S4 | Serve the three house tools from v2 records | Each tool answers in a broker test; a rough edge survives a restart and is told once when marked fixed |
| 29 | 1.0.21 | #968 (layers A9 names it) | before baseline scope (v1.0.36) | Notes and attention per session: scheduled wakes and a notification's click go to their session | `app/bus/scheduler.cpp`, A11 | Verify per-session wake routing end to end with a click target | A wake keyed to session 2 opens session 2, not the continuing one |

### window/client (A10 `app/sync/`, A11 `app/window/`, S3 `game/views/`, A13 live reload)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 30 | 1.0.70, 1.0.71, 1.0.72 | #1701, #1703, #1707 | App. 65–73: MISSING (#1701, #1703); UNVERIFIED (#1707) | The UI comes from the server: every linked window runs the server's client bundle (stamped in Hello, carried per link once the stamp differs); a hidden window takes it on the link's thread; loaded policy is validated while hidden | A10 `app/sync/server_sync.cpp`, `app/sync/window_sync.cpp`; A13 Starlark live reload of `game/views` | Ship the server's `game/views` bundle to every linked window over A10, applied even when the window is hidden | A link test: a remote window with an old stamp receives the bundle while hidden, and a bad bundle is refused with the last good kept |
| 31 | 1.0.22 | #1034 | before baseline scope (v1.0.36) | `nexus_ui`: the person's UI layer changed by talking with an AI, live, validated, undoable (show, set, unset, undo, history) | A7 broker (not served), A10 `ui-layer.json` sync, `game/views/theme.star` | Serve `nexus_ui` over the A13 validator, writing the person's layer | A broker test sets a colour, the window shows it next frame, an invalid value is refused with the reason, and `undo` restores |
| 32 | 1.0.21, 1.0.24 | #998, #1041 | before baseline scope (v1.0.36) | A refused live client-policy edit is said back to whoever applied it, draws nothing on screen, and names the setting | A13 `app/starlark/`, S3 | Return refusal reasons to the editor, never draw them | A refused edit returns "setting X: reason" to the caller and the frame is unchanged |
| 33 | 1.0.18–1.0.23 | #934, #940, #941, #942, #944, #985, #996, #1003, #1011, #1021, #1022, #1024, #1027, #1029, #1047, #1049 | before baseline scope (v1.0.36) | Sessions in a tab: several live sessions per AI (Command-N); session menu under the tab (Command-Up/Down, wraps, Command-Enter/Escape); every session named on the server (`/name`, bare `/name` answers, `/name clear`); the tab shows the AI's name only; Command-W archives (asks only when dirty); the opening prompt is hidden and leaves the session clean; per-session scroll and find state; switches are complete in their first frame | A2 reads `kSessionNames`/`kSessionClean`/`kSessionArchived` (layers A2); A10 session records; `game/views/workspace.star` (session menu); `app/window/window_shell.cpp`; spec `docs/ui-spec/10-keys-behaviour-a.md` | Build sessions-in-a-tab in v2: session records, names, menu, Command-N/W/Up/Down | A window test makes two sessions with Command-N, names one with `/name`, steps with Command-Down, and archives a clean one with Command-W without a question |
| 34 | 1.0.22–1.0.25 | #986, #1030, #1031, #1040, #1045, #1052 | before baseline scope (v1.0.36) | Load: Command-L and `/load` open the standard selector headed "Load Session"; archive asks "Archive <name>?" (Enter/Escape, no buttons) with the selection sound | S3 command table, A11 selector, spec `docs/ui-spec/07-cards-menus-bars-b.md` | Add the Load selector and archive confirm to v2's window | `/load` and Command-L open the same selector; loading an archived session brings it back into the tab |
| 35 | 1.0.20, 1.0.22, 1.0.24–1.0.26 | #973, #1060, #1035, #1046, #1056, #1063 | before baseline scope (v1.0.36) | Commands: `/account <email>` is the only account switch (`/select`, `/switch`, `/login` answer "Use /account"); `/model`, `/effort`, `/account` change only their session; `/help` (no hotkey); submitted commands recalled in history; the first Command-Enter with queued input wakes a busy AI | S3 one command table (roadmap `v2-one-commands`), A8 | Implement the slash-command table in `game/views` with per-session scope | A test types `/select x` (refused with the hint), `/model` in session 2 (session 1 unchanged), and Up recalls the last command |
| 36 | 1.0.22–1.0.25, 1.0.21 | #1039, #1048, #1032, #1055, #1023, #990 | before baseline scope (v1.0.36) | Prompt and transcript: paste or drop goes in as a quote, a lone pasted link goes in plain; person bubbles draw headings as the prompt did; nothing draws under the knight rider bar; locked table for `/` lines; still Disconnected outline; overlay fully opaque | `app/window/transcript.cpp`, `app/window/window_shell.cpp`, spec `05-prompt-entry.md`, `04-transcript.md` | Port the paste-as-quote and bar-clearance rules to the v2 prompt and transcript | A window test pastes text (quoted) and a URL (plain), and a notice never overlaps the bar rect |
| 37 | 1.0.72 | #1837 | App. 65–73: UNVERIFIED | An automatic model fallback (for example out of Fable credits) shows in the light blue switch bubble | `app/sync/session_cursor.cpp`, `app/window/transcript.cpp` | Draw automatic model switches as the blue switch bubble | A sync test with a fallback event renders "Switched to Opus. Out of Fable credits" in the switch bubble style |
| 38 | 1.0.67 | #1322 | App. 65–73: UNVERIFIED | Session menu dots in the cursor colours: blue, red, grey | `game/views/workspace.star` (session menu) | Colour each session-menu dot from its session cursor | A menu test with working, broken and stopped sessions shows blue, red, grey |
| 39 | 1.0.72 | #1879, #1860, #1846, #1871 | App. 65–73: UNVERIFIED | Client profile values: phone menu and back bar geometry; tap, drag and fling thresholds and tab drag intent; phone and tablet conversation widths from live policy; sign-in ownership messages from the profile | `game/prelude/ui.star`, `app/window/chrome.cpp` | Read these geometry, gesture and wording values from the Starlark profile | A profile override of each value changes the measured layout or gesture classification in a window test |
| 40 | 1.0.72 | #1911 | App. 65–73: UNVERIFIED | Narrow header tabs stay beside the clock, and the selected tab is revealed after resizing | `app/window/chrome.cpp` | Scroll header groups within the space left by the clock and reveal the selection on resize | Narrowing the window keeps the selected tab fully visible and none under the clock |
| 41 | 1.0.72 | #1909 | App. 65–73: UNVERIFIED | Mouse reports go to server terminal programs that request them (SGR, server-grid coordinates, orphan releases) | A11 terminal tabs, `core/window/` input | Forward requested mouse modes to the terminal's server program | A terminal test enabling `?1006h` receives SGR reports with grid coordinates for a click |
| 42 | 1.0.72 | #1894 | App. 65–73: UNVERIFIED | Per-dashboard CSS, script and panel fitting, selected by an optional stable `Dashboard.id` across tab renames; scripts locked to the profile | `game/views/workspace.star`, `game/sprint/dashboard.star`, `app/ui_kit/` | Key dashboard presentation by a stable id and load per-dashboard style from the profile | Renaming a dashboard tab keeps its style; a duplicate name is refused |
| 43 | 1.0.72 | #1750 | not in baseline | Commands run independently of staged files and uploads; mutations and goals wait behind an uploading prompt, queries pass; a stop cancels the stopped AI's in-flight sends | `app/window/window_shell.cpp`, A10 | Order commands against uploads as v1 does | A window test with a pending upload runs `/usage` at once, holds `/goal` until the upload lands, and a stop cancels the send |
| 44 | 1.0.18 | #878, #844 | before baseline scope (v1.0.36) | Touch: hide mode and the model and effort pickers as account-menu rows; Android soft keyboard up, an attached hardware keyboard is the input, a finger drag scrolls | A11, `core/window/` (Android/iOS) | Port the touch rows and keyboard handling to the v2 mobile window | On the Android emulator the soft keyboard rises on focus and a drag scrolls the transcript |
| 45 | 1.0.21 | #987 | before baseline scope (v1.0.36) | A broken session's cursor goes red at once, with the recovery owed underneath | `app/sync/session_cursor.cpp` | Make broken sessions red immediately, never busy | A cursor test: a broken session never reads working while its recovery is pending |
| 46 | 1.0.23 | #1029 | before baseline scope (v1.0.36) | A session's output window state (scroll, find bar, open details) goes with the session | A11 `app/window/transcript.cpp`, A10 | Key scroll, find and details state by session | Switching sessions restores each one's scroll and find bar |
| 47 | 1.0.58 | #1206 | Header note and App. 53–64 (PARTIALLY IMPLEMENTED; fix on `aurora/inline-math-1206`, v2 PR #2066) | One-symbol inline math draws as its character anywhere in a text step | `app/window/transcript.cpp` `render_math_unicode` (lacks `\gets`, `\leq`, `\geq`, `\neq`; `\le` corrupts `\leq`) | Land v2 PR #2066 | A transcript test renders `$a \leq b$` as `a ≤ b`, not `≤q`, and `$\gets$` as `←` |

### server/engine (A1 `app/runtime/`, A2 `app/store/`, A6, `core/supervisor/`)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 48 | 1.0.59 | #1209 | App. 53–64 `v2-merge-close-all-stop` | `/merge`: the hub carries out a merge of an AI's sessions (start, wait on busy, summary pass, open the new session, fail and restore); `/close all` | A9/A10 session records, S3 command (roadmap rows `v2-merge-keeps-archived`, `v2-merge-close-all-stop` assume it exists) | Implement `/merge` and `/close all` in v2 before their parity rows | `/merge` on two sessions produces one new session with a summary and both sources archived; a failure restores both |
| 49 | 1.0.17 (at split) | pre-split | outside baseline (pre-split, v1.0.17) | `/restart` restarts the AI's driver cleanly, keeping the conversation (blank slate per v1 #1295) | A8 `app/drivers/sessions.cpp`, S3 | Implement `/restart` as stop then start with the conversation kept | `/restart` mid-turn ends the turn, drops the queue, and the next prompt resumes the same harness session |
| 50 | 1.0.65 (part) | #1301 | App. 65–73: roadmap `t-v2-stop-clears-harness-later` (note stale) | A stop also clears the harness's own tasks and timers (driver ended at its first idle point, same session resumed on the next prompt); Claude durable crons and RemoteTrigger refused | `app/drivers/sessions.cpp`; roadmap `t-v2-stop-clears-harness-later` (todo; its row still says "open") | Update the roadmap row (v1 #1301 merged in 1.0.65) and implement it | A stop during a harness `CronCreate` leaves no timer firing after it |
| 51 | 1.0.72 | #1979 | App. 65–73: UNVERIFIED | Driver stderr never lands in retirement notices after a server swap; partial log lines are drained before swap and rollback exec | `core/supervisor/`, `app/engine/engine_main.cpp` (log relay) | Drain and split log lines before a swap so no driver notice inherits stderr | A swap test with a driver mid-line shows a clean retirement notice and the full line in the log |
| 52 | 1.0.72 | #1764 | App. 65–73: UNVERIFIED | Automatic config pushes are deferred during macOS background startup | A12 `app/edges/` (config repo), S5 | Defer config-repo pushes until the login session is up | A background-start test sees no push until the deferral ends, then one push |
| 53 | 1.0.72 | #1841 (part) | App. 65–73: UNVERIFIED | Config writes are refused when committed journal bytes are missing; a restored history can be retried | A2 `app/store/journal.cpp`, S5 `game/fleet/records.star` | Check the history journal's committed size before any write | A store test truncates the journal, and the next write is refused with both files intact |
| 54 | 1.0.21 | #1043 (layers A6 names it) | before baseline scope (v1.0.36) | Housekeeping runs at most once across swaps; the swapped-to image adopts the running pass by its status | `app/jobs/housekeep.cpp` | Verify cross-swap adoption with a live housekeeping pass | A swap during housekeeping shows one pass, adopted, not two |
| 55 | 1.0.59 | aa0bcece4 (inside #1209) | Header note (cited there as `ca152a164`; UNVERIFIED) | Every store entry keeps when it was stored (`at_ms`), stamped by the hub, so `/merge` can order sessions' entries by time | A2 `app/store/store.cpp` (no `at_ms` at `ab213fd2`; the bus has its own) | Add a stored-at stamp to store entries, read through by older readers | A store test writes two entries and reads back increasing `at_ms`; a 1.0 store without it still loads |

### policy/config (S2 `game/policy/`, A4, A12)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 56 | 1.0.72 | #2049 | App. 65–73: MISSING | Every AI commits under its own git identity: `GIT_AUTHOR_*`/`GIT_COMMITTER_*` from `startup.git_name`/`git_email` (defaults: capitalised name, `<name>@<domain>`), on every harness; a bad address refuses the start | S2 `game/policy/credentials.star`, A8 `app/drivers/wall_spec.cpp` (env), A4 `app/users/` | Give each AI's driver and walled commands its four git identity variables from its registry row | A walled `git commit` by two AIs records two distinct authors, and a malformed `git_email` refuses the start with the reason |
| 57 | 1.0.68, 1.0.69 | #1338, 6e32fe0a | App. 65–73: #1338 `t-v2-git-domains` (disputed, see below); 6e32fe0a MISSING | git-connect reaches a second git host (a closed list of hosts, the AI's own alias, the home may leave GitHub); per-AI extra repo routes per host (owner/name or owner wildcard), matched exactly | S2 `game/policy/ssh_github.star`, A7 `app/broker/ssh_github.cpp`, A12 `app/edges/git.cpp` | Add `git_hosts` with per-AI aliases and repo route lists to v2 policy and the git edge | A policy test: an AI's push to its listed repo on the second host passes, an unlisted repo and another AI's alias are refused, and a malformed list refuses the whole parse |

### tools (nova-*: S4–S8, A12)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 58 | 1.0.70 | #1445 | not in baseline | Packaged fleet plays pinned to nova-tools v2.0.123: `admin-login`, `ai-logins`, `ai-users-macos` plays; tailnet ACL as `tailscale-acl.hujson` | S6 `game/fleet/orchestrator.star`, `game/prelude/pins.star`, A12 `app/edges/plays_runner.cpp` | Bring v2's play list and pins level with nova-tools v2.0.123 | `nexus_fleet plays` on v2 lists `admin-login`, `ai-logins` and `ai-users-macos` |
| 59 | 1.0.72 | #1841 (part) | App. 65–73: UNVERIFIED | The staged fleet controller's Python tree and private uv copy are verified against independent SHA-256 pins | A12 `app/edges/plays_runner.cpp`, `game/prelude/pins.star` | Verify the plays runner's staged controller against pinned digests before use | A planted byte in the staged tree refuses the play with the digest mismatch |
| 60 | 1.0.33 (by name) | #1070 | before baseline scope (v1.0.36) | `nexus_discord`, with `nexus_bsky` #1068 and `nexus_mail` #1069 (rows `v2-*-tool`; code in `app/broker/social_services.cpp`) | A7 | Already on roadmap by name; listed because the readiness review finds no production TLS or credential path | Each tool completes one real call per AI against its service with the AI's own credential |
| 61 | 1.0.17 (at split) | pre-split | outside baseline (pre-split, v1.0.17) | Native `nexus_cairn`, `nexus_roadmap`, `nexus_reserve`, `nexus_config` and `nexus_registry` (today bridged to nova-* binaries) | S4 `game/tools/*.star`, S5 | Replace the bridge with the Starlark tools (open folds tracked elsewhere) | Each tool answers with no nova-* binary on PATH |
| 62 | 1.0.18 | #930 | before baseline scope (v1.0.36) | `nexus_sandbox run` with no read or write runs a probe cold in the AI's work directory (read only) | A7 broker bridge, A5 | Default an argument-less sandbox run to the AI's work directory | `nexus_sandbox run uname` with no dirs succeeds from the work directory |

### platforms (core/link, core/window, core/platform)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 63 | 1.0.72 | #1914 | App. 65–73: `ios-ssh-edges` (disputed, see below) | iOS: the device's ssh key lives in the Keychain, this device only, moved from its file as the same key | `core/link/bootstrap.cpp`, `core/platform/` (Apple) | Store the iOS link key in the Keychain this-device-only, migrating the file key | An iOS unit test migrates a file key, removes the file only after verifying it, and the fingerprint is unchanged |
| 64 | 1.0.72 | #1777, #1767, #1855 | App. 65–73: UNVERIFIED | Mobile link: files synced before and after atomic replacement; an exact saved host pin across SSH key types; a short caption naming only the failing step | `core/link/bootstrap.cpp`, `core/link/session.cpp` | Port the device-file writer, exact host pinning and step captions to v2's link bootstrap | A link test: a changed host key type is refused against the saved pin, and a failure shows "<step> failed" only |
| 65 | 1.0.72 | #1859 | App. 65–73: UNVERIFIED | Linux: setup and the window agree on the global hotkey's owner | `core/window/linux.cpp`, setup | Make one owner decision shared by setup and the window | Setup taking the hotkey makes the window not register it, and the reverse |
| 66 | 1.0.21, 1.0.19 | #976, #979, #970 | before baseline scope (v1.0.36) | iOS: long emails stay inside the account card; the Server dialog says what to type in one sentence with a whole example; the approved app icon on every platform | A11, `core/cmake/` packaging | Port the dialog layouts and the icon set | iPhone and iPad goldens of both dialogs match, and every package carries the icon |
| 67 | 1.0.73 (pin moved by the sync) | — (Prax fork commits 84f3f94d, bcbb0269, c99549fe, 77764d7c) | not in baseline | The sync moved v2's Prax `fork` pin to 77764d7c (from fd5c91c6): UIKit and Android hardware keyboard as the input, macOS modifier repeat; the `main` pin da2c9c6d (the fork's main) has none of the four | `cmake/prax.cmake` (`nexus_prax_url_main`), the fork's `main` | Merge 84f3f94d, bcbb0269, c99549fe and 77764d7c into the fork's main, and bump the `main` pin | `git merge-base --is-ancestor 77764d7c <main pin>` exits 0 |

### security (A5 `app/wall/`, A3, A1 loader)

| # | v1 release | main PR(s) | parity row | v1 feature (one line) | v2 home (file or layer) | card (one line, imperative) | done check (one line, verifiable) |
|---|---|---|---|---|---|---|---|
| 68 | 1.0.72 | #1861 | App. 65–73: "covered" (disputed, see below) | A configured wall root that is, or passes through, a link holds nothing; grants are judged as they resolve; the floor (`~/.ssh`, `~/.nexus` except a read of its builds, `~/.config/nova-bus`, credential stores) is never granted whatever the root; openat2 on Linux | `app/wall/policy.cpp` (`wall_floor`, `realpath` walk), `app/wall/linux.cpp` | Refuse any root with a link component, and apply the floor after resolution | A wall test swaps a granted directory for a link to `~/.ssh`: the plan grants nothing there; a root that is its own real path still works |
| 69 | 1.0.72 | #1823 | App. 65–73: MISSING | macOS profile drops the `com.apple.SecurityServer` Mach lookup (keeps trustd); `/dev/shm` loses execute; a linked `resolv.conf` grants only the resolved file, and nothing under net-deny | `app/wall/policy.cpp` (allows SecurityServer near line 1770; `/dev/shm` rule near line 1940), `app/wall/linux.cpp` `detect_resolver_dir` | Remove the SecurityServer lookup, strip `/dev/shm` execute, and grant the resolver file, not its directory | Wall tests: the Darwin profile has no SecurityServer; the Linux plan's `/dev/shm` lacks execute; a net-deny plan has no resolver grant |
| 70 | 1.0.72 | #1778 | App. 65–73: UNVERIFIED | Team-signed renderer updates require macOS library validation; the mapped CodeDirectory is checked before activation, and unvalidated reloads are refused | A1 `app/runtime/loader.cpp`, `core/cmake/macos_signing.cmake` | Require library validation for the hot-reloaded `application.dylib` on team builds | A reload of a module signed by another team, or with validation off, is refused and the old module stays |
| 71 | 1.0.17 (at split) | pre-split (roadmap `fn-parity-secret` is a v1 row) | #1713 App. 65–73: UNVERIFIED; the tool itself before baseline scope (v1.0.36) | `nexus_ask_secret`: ask the person, in the masked dialog, to paste a secret for a linked account; returns stored or refused: reason; the value never crosses the tool | A7 broker (not served), A3 vault, `app/window/secret_dialog.cpp` (dialog exists) | Serve `nexus_ask_secret` end to end into the A3 vault | The `ask_secret_cases.json` cases (v1 #1713) pass against the v2 broker: stored, cancelled, timeout, busy, no-client |


## Already covered in v2

| v1 PR | Behaviour | v2 code |
|---|---|---|
| #1298 (1.0.65) | Quote a reply image by double-click; Copy Image at original resolution; mixed rich/plain copy (baseline App. 65–73 "covered"; roadmap `t-v2-quote-and-copy-images` is still todo) | `app/window/transcript.cpp` `quote_image_into_draft`, `copy_image_at_original_resolution` |
| #1330 (1.0.68) | The commit guard reads raw commit objects, not git log's re-encoding | `app/edges/commit_identity.{h,cpp}` |
| #1061, #1062 (1.0.26) | `/update` checks the harness and models; every harness refreshes on next use, and catalogs expire daily | `app/drivers/harness_update.{h,cpp}` (layers A8) |
| #982 (1.0.21) | Push guard on every harness | `app/wall/` (push guard; layers A5) |
| #980 (1.0.21) | Per-AI tmp in every harness's wall | `app/wall/` (`TMPDIR`; layers A5) |
| #1014, #984 (1.0.21) | No ceiling on a tool's `timeoutSeconds` | `app/broker/mcp_server.cpp` (no `maximum` on any `timeoutSeconds`; layers A7) |
| #1025 (1.0.21) | Configurable sub-agent limit (since raised to 1024) | `app/drivers/wall_spec.{h,cpp}` `clamp_max_subagents` |
| #972 (1.0.20), engine only | Repeating timers | `app/jobs/timers.cpp`, `app/bus/scheduler.cpp`; the MCP surface is row 19 |

## Already on the v2 roadmap (by PR number or by name)

These are carried by a v2 row; almost every such row's task is still `:state :todo`.

- By number (111 PRs, each found in `docs/roadmap.sexp`, `docs/v2-v1-parity.md` or the layers doc at `ab213fd2`; #1209, #1134,
  #1213 and #1301 are cited only for part of their behaviour, so rows 48, 27 and 50 carry the rest; #1301's row still says
  "open" though it merged in 1.0.65):
  #846, #870, #931, #943, #945, #975, #977, #991, #995, #999, #1013, #1015, #1017, #1019, #1042, #1051, #1064, #1065,
  #1070, #1071, #1072, #1106, #1107, #1114, #1116, #1118, #1119, #1121, #1122, #1123, #1126, #1129, #1130, #1131,
  #1132, #1133, #1134, #1135, #1136, #1138, #1139, #1140, #1141, #1142, #1146, #1149, #1150, #1153, #1154, #1156,
  #1158, #1159, #1160, #1161, #1164, #1165, #1166, #1167, #1168, #1169, #1170, #1171, #1172, #1173, #1174, #1175,
  #1176, #1177, #1178, #1180, #1181, #1182, #1183, #1184, #1185, #1186, #1187, #1188, #1189, #1190, #1191, #1192,
  #1193, #1195, #1196, #1197, #1198, #1199, #1200, #1201, #1202, #1204, #1207, #1209, #1211, #1213, #1214, #1215,
  #1216, #1217, #1219, #1222, #1223, #1225, #1242, #1272, #1293, #1295, #1298, #1301, #1302
- By name in the layers doc or roadmap:
  - #1066 (`nexus_ssh` jobs on the ledger, S4)
  - #1067 (`v2-wall-broker-hardening`)
  - #1068, #1069, #1070 (`v2-bsky-tool`, `v2-email-tool`, `v2-discord-tool`)
  - #933 (`t-fa-hook-kept`, S8)
  - #968 (`notes-per-session`, A9)
  - #1000 (`v2-one-client-home`)
  - #1043 (housekeeping adoption, A6)

## No port needed

- Release version bumps: #965, #971, #1007, #1028, #1036, #1038, #1050, #1054, #1143, #1147, #1179, #1203, #1205, #1208,
  #1210, #1212, #1221, #1224, #1257, #1299, #1310, #1319, #1324, #1341, 331e3daf (1.0.69), #1702, #1704, #2056, #2059.
- CI tuning: #839, #949, #953, #956, #963, #964, #967, #1155, #1328, #1329, #1335, #1905, #2007, #2057.
- Tests only: #981, #992, #1009, #1044, #1053, #1057, #1194, #1710, #1713 (its cases are row 71's done check), #1731,
  #2043.
- TLA+ trace or model only: #1870, #1888.
- Docs, roadmap or README only:
  - #928, #950, #962, #978, #1059, #1144, #1162, #1163, #1315, #1711
  - #1339, #1340, #1342, #1343 (v1 roadmap rows; #1339's behaviour shipped as #1837, row 37; #1340 and #1342 shipped as
    the 1.0.69 commits, row 23)
  - #1824 (store-growth measurement and a proposal; no behaviour)
  - c5bb693f, 6a3a94c0, 904954a2, eb8341f6, 1b86428f (README)
  - 106222c1, b6767fc5, bcd0d57f, b40bd321, 16566f68 (post-v2 fleet plan, ported as `post-v2-fleet`)
- v1-only internals with no v2 counterpart:
  - #2048, #2050 (Python `Turn` copying `args`)
  - #2058 (deploy of the v1 Python policy runtime; v2 policy is Starlark)
  - #1780 (one wake vocabulary for the two v1 driver codebases; v2 has one C++ driver)
  - #1783 (three v1 tool-deadline definitions made one; v2 has one broker and no ceiling)
  - #946 (v1 policy-native heap limit thread)
  - #2001 (v1 `kSchemaBuild` constant)
  - #939 (v1 packaged plays follow nova-tools main; superseded by #1445, row 58)

## Discrepancies with the baseline

Checked against `bb73e4f9..01058c7a` and `ab213fd2`. Every PR number the baseline names is in the range except #2066,
which is a v2 fix PR (correctly labelled as such). Every release it states matches git: #1206 in 1.0.58, #1217 in
1.0.62, the `at_ms` stamp in 1.0.59, #1301 in 1.0.65, and #2058 in 1.0.73.

1. **Wrong commit hash.** The header note's v1.0.59 `at_ms` commit `ca152a164` does not exist in either clone. The
   change is `aa0bcece4` ("store: every entry keeps when it was stored (at_ms), stamped by the hub"), inside #1209
   (merge `55c9a53f4`, 1.0.59). See row 55.
2. **#1861 is not covered.** App. 65–73 counts it covered by `app/drivers/wall_spec.cpp`. The only symlink refusal
   there is in `write_win32_file` (a staged file write), not a wall root. `app/wall/policy.cpp` still resolves a
   linked root with `realpath` and grants the target. #1861 stays a port (row 68).
3. **#1338 is mapped to the wrong task.** App. 65–73 maps it to `t-v2-git-domains`. That task is about access domains
   (mas may read robot, not the reverse); it says nothing of a second git host carrying an AI's home or its per-AI
   alias. Port kept (row 57).
4. **#1914 maps to a parked v1 row.** App. 65–73 maps it to `ios-ssh-edges`, which is a v1-area row marked `:later` and
   "parked with the platform and not fixed", not a v2 task. Port kept (row 63).
5. **#1708 and #1747 map to v1 rows.** Their carriers, `t-fn-toolbox-loud` and `t-fn-parity-images`, are v1-area
   harness-parity rows (`:todo`), not milestone `v2` rows. They are cited, but the v2 port rows stay (5, 7).
6. **Behaviour changes in 1.0.65–1.0.73 the baseline omits.** It says all other commits in range are bumps, CI, docs
   or tests. It misses these:
   - #1745 (provider throttles out of recovery)
   - #1750 (commands vs uploads)
   - #1445 (fleet play pins)
   - the 1.0.69 stopped-state commits `23925d62`, `fa11243a`, `72367005`, `4415e1e6`, `36629dbc` (friend-note
     kinds)
   - the Prax pin move (rows 4, 43, 58, 23, 67)
7. **Not every v1.0.53–1.0.64 change has a row.** App. 53–64 says every user-visible change maps to a roadmap task,
   but #1206 and the `at_ms` stamp are its own stated exceptions. With those, the claim holds for the PRs checked
   here.
8. **#1733 has no carrier.** Its carrier `t-v2-fable-catalog` does not name it; the baseline says so itself ("theme
   only"). It is kept as a port (row 6).
9. **#1298 is covered, not just roadmapped.** The baseline is right that it is covered in code (`transcript.cpp`). The
   roadmap task `t-v2-quote-and-copy-images` is still `:todo`, so the roadmap and the code disagree. This list now
   counts #1298 as covered.
