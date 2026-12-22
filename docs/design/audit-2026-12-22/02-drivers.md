# 02 — Drivers and real turns (nexus v2 at e78f32ba9)

Reviewer area: `app/drivers`, `drivers/`, the driver side of `app/engine`. Read-only review. Nothing was built or run.

## 1. Summary

- No provider has completed a real turn against a real vendor CLI in v2. Every driver test runs against `fake_vendor_cli` or scripted fixtures, and the repo's own acceptance doc says the live Mac checks are still open.
- Only the admin AI could plausibly finish a plain text turn, and only on Claude or Codex with credentials enrolled outside nexus. Non-admin AIs cannot read their own account home under the wall. No AI gets the nexus MCP tools. Grok and Antigravity point at profile files nothing writes.
- Sign-in, supervision and wakes are mostly library code that production never calls. Nothing maps an auth failure to `NoCredential`. A peer message cannot start a driver. Background-agent wakes are recorded but never sent.

## 2. Per-provider readiness

"Admin" is the one unwalled seat. "Walled" is every other AI. "Fresh" means no stored vendor session.

| Provider | Launch (wall_spec.cpp) | Handshake | Fresh first turn | Walled AI | nexus tools (MCP) | Sign-in | Verdict |
|---|---|---|---|---|---|---|---|
| Claude | `claude --print --verbose --input-format stream-json --output-format stream-json` (1308-1327). No permission mode, no `--include-partial-messages`, no MCP config, no token fd. | `control_request initialize`, no wait (1118-1123) | Text works in code. Tools that need permission are denied (no bypass mode). | Fails: account home not readable (F-C1) | None (F-C2) | None (F-H7) | Admin only, text only, pre-enrolled only. Not live-tested. |
| Codex | `codex app-server --stdio` plus `-c` overrides, with no `mcp_servers` (1336-1340, 753-793) | initialize → initialized → thread/start, gated, 30 s timeout (sessions.cpp:1158-1199, 21) | Works in code. Prompts queue until the thread is bound. | Fails: CODEX_HOME not readable or writable (F-C1). Nested Codex sandbox is UNVERIFIED. | None (F-C2) | None (F-H7) | Admin only, pre-enrolled only. Not live-tested. |
| Grok | `grok agent --no-leader --agent-profile <home>/nexus-(bus-)agent.md stdio` (1397-1400). Nothing writes that file. | initialize plus session/new, written back to back | Fails: `session/prompt` goes out with `sessionId:""` (F-H2) | Fails (F-C1) | None | None | Not ready. Missing profile, empty sid, unanswered permission requests (F-H1). |
| Antigravity | `agy acp ... --agent nexus-project|nexus-dialogue --sandbox` (1342-1390). Agent and room files are never written (F-H3). | as Grok | Fails: empty sid (F-H2) | Fails (F-C1) | None | None | Not ready. |
| Muse | `muse serve ...` (1404-1431). The room is written in start_driver (sessions.cpp:1060-1066). | initialize plus session/start, back to back | Fails: `turn/start` with `sessionId:""` (F-H2) | Fails (F-C1) | None | None | Second turn plausible for the admin. `approval/request` goes unanswered (F-H1). |

Evidence that no test ever reached a real CLI: `app/drivers/tests/fake_vendor_cli.cpp:1-30` and `app/drivers/tests/CMakeLists.txt:27-53`. `docs/v2-desktop-acceptance.md:23` says the dual-provider test uses "scripted Codex and Claude processes", and :46 says "The live Mac checks remain open". Grok, Antigravity and Muse are not in the live plan at all.

## 3. Findings (by severity)

### Critical

**F-C1. A walled driver cannot read or write its own account home. Every non-admin AI fails at its first turn.**
- Where: `app/engine/wall_enforcer.cpp:411-433` (login_home is used only for deny rules; write roots are project_dir, `state_dir/tmp` and memory_dir). `app/wall/policy.cpp:1562-1605` (the only grants). `app/wall/policy.cpp:1764` (`deny default`). `app/drivers/wall_spec.cpp:367-405` (the driver env points `HOME`, `CLAUDE_CONFIG_DIR`, `CODEX_HOME`, `GROK_HOME`, `TMPDIR` and `--gemini-dir` into `accounts/<acct>/`). `engine.cpp:740-746` (no read_dirs are set).
- What happens: under `sandbox-exec`, the CLI cannot read its file-based credentials (v2 forces file storage for Codex, Antigravity and Muse) or write session state. TMPDIR points at the unwritable `<account_home>/tmp`, while the writable tmp is `state_dir/tmp`.
- Scenario: a second, non-admin Codex AI gets its first prompt. thread/start cannot write `CODEX_HOME/sessions`, so the boot fails ("Codex thread open failed").
- Fix: grant `account_home` (minus `.ssh` and the secrets dirs) as a write root for the driver process, and point TMPDIR at the wall's tmp.

**F-C2. No vendor driver is given the nexus MCP tools.**
- Where: `sessions.cpp:1243-1246` and `:1448` call `start_driver(id)` with no fds and no dial_fd. `sessions.cpp:1125-1127` calls `encode_session_open` without `project_tools` (`adapters.h:96` defaults it to nullptr). The Claude argv has no `--mcp-config` (`wall_spec.cpp:1308-1327`). Codex overrides have no `mcp_servers` (`wall_spec.cpp:753-793`). Grep finds no production assignment of `mcp_socket` or `dial_fd`.
- What happens: AIs have no `nexus_bus_send`, `nexus_bus_status` or any other `nexus_*` tool. v1 passed `mcpServers: { nexus: ... }` (`drivers/claude/src/main.ts:205`).
- Scenario: an AI is asked to message a friend. It has no tool to do it.
- Fix: give start_driver the broker bridge (dial_fd or socket) and emit each harness's MCP config (Claude `--mcp-config`, Codex `-c mcp_servers.nexus`, ACP `mcpServers`).

### High

**F-H1. Agent-to-client JSON-RPC requests are never answered. The turn hangs with no deadline.**
- Where: `HarnessAdapter::feed_vendor_line` (`adapters.cpp:2191`) only turns lines into events and has no way to write a reply. Only the Grok child batch answers `session/request_permission` (`grok_batch.cpp:1052-1060`). v1 answered every request: permission, Muse `approval/request`, and -32601 for anything else (`drivers/rpc/nexus_rpc/driver.py:275-300`).
- Scenario: a Grok or Antigravity main session sends `session/request_permission` before a tool call. The turn stays open until /restart. /stop only sends `session/cancel`, which the agent may hold while it waits.
- Fix: add an adapter reply channel. Answer permission and approval requests by policy and every other request with -32601, as v1 did.

**F-H2. Grok, Antigravity and Muse send the first prompt with an empty session ID.**
- Where: `sessions.cpp:1118-1129` writes initialize and session/new|start, then `open_turn_internal` writes the prompt at once (`sessions.cpp:1243-1250`, `1211-1217`) using `rt.snap.vendor_session_id`, which is still "". The boot gate exists only for Codex (`sessions.cpp:1112-1117`, `1251`). The sid is bound only when the session/new result arrives (`adapters.cpp:2682-2698` → `sessions.cpp:2162-2164`).
- Scenario: a new Grok AI gets "hello". `session/prompt {"sessionId":""}` is rejected, and the error closes that turn (`adapters.cpp:2657-2671`).
- Fix: generalise the Codex boot gate to every JSON-RPC harness. Queue prompts until session/new|load|start answers.

**F-H3. Standing instructions, the Grok profile and the Antigravity room are never written.**
- Where: `load_instructions_and_room` (`sessions.cpp:957-997`) has no production caller (grep shows only tests), so `startup_context` is always empty. Grok's argv names `<home>/nexus-bus-agent.md` or `nexus-agent.md` (`wall_spec.cpp:1397-1399`), and no v2 code writes them (only v1 `grok_account.py:109`). Antigravity's `--agent nexus-project` and its `settings.json` come only from `write_antigravity_room` (`wall_spec.cpp:566-628`), which is reached only through that uncalled function.
- Scenario: Grok starts with a missing `--agent-profile` file. Every AI runs without AGENTS.md or MEMORY.md.
- Fix: call `load_instructions_and_room` at session provision and on each start. Write the Grok profiles there.

**F-H4. Claude runs in print mode with no permission mode and no partial messages.**
- Where: `wall_spec.cpp:1308-1327`. v1 used `permissionMode: 'bypassPermissions'`, `canUseTool → allow` and `includePartialMessages: true` (`drivers/claude/src/main.ts:201-204`). Nothing writes a Claude settings file (grep of `.claude` in app/).
- What happens: Edit, Write and Bash are denied in `-p` mode unless allowed. The `stream_event` path (`adapters.cpp:2369-2392`) never fires, so replies arrive one whole message at a time. Denial in print mode is Claude Code's documented behaviour, not run here.
- Scenario: the acceptance step "create a scratch file and read it back" fails for Claude.
- Fix: add `--permission-mode bypassPermissions` (admin) or a policy-based permission tool, plus `--include-partial-messages`.

**F-H5. Peer messages cannot start a driver. Only the person's prompt does.**
- Where: the bus sink returns `FailedStart` when `!driver_alive || driver_down` (`engine.cpp:89-93`). Drivers start only inside `open_turn_internal` (`sessions.cpp:1243-1246`), and `docs/accounts.md:224` confirms "The driver starts on the first prompt". The bus keeps the message `WakeFailed` (`bus.cpp:1799-1806`), and each retry hits the same check.
- Scenario: after a server start, or after a crash during a turn (`driver_down`, `sessions.cpp:2484-2489`), friends' messages to that AI sit in WakeFailed until the person types in its tab.
- Fix: in the sink, call `submit_prompt` when the session is not running and not held (it already starts the driver), and set `driver_down` only on a held state.

**F-H6. A stdout line over 1 MiB fails the nexus turn while the CLI keeps working.**
- Where: the reader is capped at 1 MiB (`process_posix.cpp:54`, `protocol.h:24`). Any dropped line during a turn becomes an `Error` that closes the turn (`sessions.cpp:2435-2443`). v1 read 64 MiB (`driver.py:84`).
- Scenario: Claude reads a 1 MB image or file. The `user/tool_result` echo exceeds 1 MiB and nexus ends the turn. Claude's later output is dropped (`adapters.cpp` `result` ignores `active_turn==0`), and the next prompt lands inside a still-running vendor turn.
- Fix: raise the read cap to 64 MiB for vendor harnesses, and log or skip an oversized line instead of failing the turn.

**F-H7. No sign-in path exists for any real CLI.**
- Where: no adapter emits `ErrorCode::NoCredential`. The only codes used are UsageLimit, RateLimit and Harness (`adapters.cpp:151,155,2467,2588,2666-2670,3445-3450`), so `sign_in_held` (`sessions.cpp:2241-2243`) is never set. `opts.login` and `claude_token_fd` are never set in production (grep). The engine routes only info, usage, stop, restart, clear, model, effort and notice (`engine.cpp:1816-1847`), so `/signin` (`sessions.cpp:2841`) is unreachable. `clear_account_sign_in_hold` has no caller. The hold is per session, not per account (`sessions.cpp:2241`).
- What happens: missing or expired credentials give a generic error each turn. After a Harness error the queue drains straight into the next failing turn (`sessions.cpp:2302-2304`), so queued peer prompts are used up one by one. There is no retry loop, but there is no hold either.
- Scenario: the Codex token expires overnight. Every peer message that arrives is accepted into a turn that fails, and is lost.
- Fix: classify each vendor's auth errors as NoCredential, hold every session on that account, route `/signin` and a login spawn (`opts.login`), and resume exactly one prompt.

**F-H8. A usage limit with no reset time locks the session, including the person's own prompts.**
- Where: `limit_reported(nullopt)` and `exhausted()` set `out_=true, reset_at_=0` (`credits.cpp:93-107`). `check_reset_auto_wake` never fires when `reset_at_==0` (`credits.cpp:148-160`). The person's prompt runs `can_admin_start` with `credits_out=out()`, which is refused (`sessions.cpp:1535-1552`, `credits.cpp:183-185`). Codex `usageLimitExceeded` carries no reset (`adapters.cpp:149-153`), and ACP or Muse quota errors carry one only if `data.resetsAt` is present (`adapters.cpp:2660-2667`). /restart does not clear credits (`restart.cpp`).
- Scenario: a Grok quota error without resetsAt. The AI is stuck until its account is changed in config.
- Fix: when no reset is known, hold peers and wakes only, always let the person's prompt through, and let /restart clear the hold.

**F-H9. A background agent that finishes while the AI is idle never wakes it.**
- Where: `ChildAgents{wake_required}` only sets `wake_pending` (`sessions.cpp:2176-2178`). The flag is used only by the credit-reset, sign-in, end-stop and account-clear paths (`sessions.cpp:1895, 2002, 2047, 2668`). Claude emits that wake on background completion (`adapters.cpp:2318-2320`).
- Scenario: Claude launches a background agent, ends its turn, and the agent finishes. The AI never hears about it. This is a v1 regression.
- Fix: when `wake_pending` is set and no turn is open and the AI is not stopped or held, call `send_automated_wake` from the poll.

### Medium

**F-M1. Codex quota windows each decide the account hold, so a healthy window lifts an exhausted one.**
- Where: `adapters.cpp:3510-3519` emits one Quota per window. `sessions.cpp:2197-2214`: any row under 100% calls `clear_account_credits`, which wakes every session on the account.
- Scenario: the 5 h window is at 100% and the weekly at 30%. Each `rateLimits/updated` clears the hold and wakes siblings into failing turns.
- Fix: decide on the whole rate-limit snapshot (any window at 100% without fallback means out).

**F-M2. A Grok sub-agent's Wake opens a turn on an AI the person stopped.**
- Where: the Wake handler opens a turn with no `stop_rule::opensByItself` check (`sessions.cpp:2307-2313`). `open_turn_internal` does not check it either (`sessions.cpp:1231-1247`). The source is `adapters.cpp:3343-3348`.
- Fix: check `stopped_by_person` in the Wake handler and hold the wake.

**F-M3. ACP `session/load` history replay is appended to the new turn.**
- Where: the prompt is written right after `session/load` (`sessions.cpp:1124-1129`, then `1243-1250`). Any `agent_message_chunk` with `active_turn != 0` becomes reply text (`adapters.cpp:3218-3230`), and only Antigravity filters by sessionId (`adapters.cpp:2910-2915`).
- Scenario: after a crash or /restart, Grok's first reply contains its old conversation. That the vendors replay history is ACP-spec behaviour, UNVERIFIED for these CLIs.
- Fix: drop session/update until the session/load response arrives (this shares a gate with F-H2).

**F-M4. A live upgrade is refused while any driver process exists, and idle drivers never exit.**
- Where: `save_handover` refuses if any `driver_pid > 0` (`engine.cpp:3335-3343`), and drain refuses on that (`engine.cpp:4303`). `HandoverProcessState` holds an in-memory `shared_ptr<unique_ptr<ProcessHandle>>` (`process.h:23-37`). `detach_session_for_handover` and `open_for_swap` have no production caller. `engine_main.cpp:130,188` call `open(false)`.
- Real gap: there is no fd passing across processes (stdin and stdout pipes plus reader state), no adoption by pid in a new process, and no idle-reap to let drain proceed. Because persistent stdio CLIs stay alive, upgrades are deferred indefinitely.
- Fix: in the short term, stop idle drivers before a drain (they restart lazily). In the long term, pass pipe fds with SCM_RIGHTS and serialize the reader and adapter state.

**F-M5. /stop has no deadline.**
- Where: `blank_slate` writes the interrupt and waits for the CLI (`sessions.cpp:1863-1876`). Only restart has the 10 s cut (`restart.cpp:24,117-127`).
- Scenario: a CLI ignores the interrupt (see F-H1). The turn stays open and the partial reply is never sealed.
- Fix: reuse the restart deadline. After 10 s, seal the reply with a cut notice and kill the process group.

**F-M6. Grandchildren are orphaned once the root process has been reaped.**
- Where: the group kill happens only `if (!reaped_)` (`process_posix.cpp:59`, `164`). The EOF-grace reset then drops the handle (`sessions.cpp:2484`).
- Scenario: Claude exits while a Bash background job holds stdout. The job survives forever. Whether tools escape the group with setsid is UNVERIFIED.
- Fix: always `kill(-pgid, SIGKILL)` on reset, even when reaped.

**F-M7. Drivers run with no PATH, USER, SHELL or TERM.**
- Where: `build_process_env` starts from `base_env` (`wall_spec.cpp:359-418`), and `start_driver` never sets `base_env` (`sessions.cpp:1036-1059`, grep).
- Scenario: a CLI installed as an npm `#!/usr/bin/env node` shim cannot find node outside `/usr/bin:/bin`. Shell tools lose `/opt/homebrew/bin`.
- Fix: pass a scrubbed base env with PATH, USER, SHELL and TERM, as v1's `harnessEnv` did.

### Low

**F-L1. Per-AI config in ais.json is ignored at provision.**
- Where: `engine.cpp:740-746` sets only session_id, ai_name, harness, account, binary, account_home and project_dir. Model, effort, max_subagents, memory_dir, keep_out and read_dirs stay at their defaults.
- Fix: map them from the roster.

**F-L2. Child labels, models and efforts never leave the driver manager.**
- Where: there is no consumer outside `app/drivers` (grep). The projection carries only `child_agents` as a count (`engine.cpp:2364`). The cap and environment for 1024 children are correct (`wall_spec.h:17-19`, `protocol.h:30`). Muse is capped at 64 by its vendor.
- Fix: project the labels, models and efforts to the pips and to `who`.

**F-L3. Vendor stderr goes straight to the server's stderr.**
- Where: `process_posix.cpp:348-351` (no fd 2 redirect). This is drivers L8.
- Fix: give each driver its own stderr pipe and log it, redacted.

**F-L4. Usage reporting is per session, not persisted, and partial.**
- Where: the meter is not in `serialize_session` (`sessions.cpp:48-126`). Claude has no quota percentages (only `rate_limit_event` "rejected", `adapters.cpp:2462-2473`). The Antigravity quota poll `apply_antigravity_quota_json` has no caller. Nothing aggregates usage per account.
- Fix: keep a per-account meter in the store, fed by every session on that account.

**F-L5. /restart sends SIGKILL with no SIGTERM grace.**
- Where: `restart.cpp:165`, `process_posix.cpp:173`.
- Scenario: the vendor's session file may miss its last write before the "resume".
- Fix: send SIGTERM, wait up to 2 s, then SIGKILL.

UNVERIFIED, not counted:
- Codex's own `workspace-write` seatbelt nested inside nexus's `sandbox-exec` may fail on macOS (`wall_spec.cpp:767-776`).
- On Linux, `nexus-wall-exec` may replace the driver env with `plan.env` (HOME=project_dir).

## 4. Earlier IDs

| ID | Claim | Status | Evidence |
|---|---|---|---|
| fable-whole H19 | The five drivers cannot complete a turn against the real CLIs | OPEN | Fakes only (`app/drivers/tests/fake_vendor_cli.cpp`). F-C1, F-C2, F-H1–H4. `docs/v2-desktop-acceptance.md:23,46`. |
| drivers H9 | No supervision: no restart with backoff, no "starts held" | OPEN (partly mitigated) | A lazy start on the person's prompt (`sessions.cpp:1528-1552`) is the only recovery. A crash during a turn sets `driver_down` (`sessions.cpp:2484-2489`). Peers cannot restart it (`engine.cpp:89-93`). There is no backoff or starts-held state. `admin_start` has no production caller. |
| fable-whole H12 | A dead CLI kills the server with SIGPIPE; a stalled one freezes it | CLOSED | SIGPIPE is ignored process-wide and reset in the child (`process_posix.cpp:24-40,68,285,347`). EPIPE is handled (`:219-227`). I/O is non-blocking with a 2 ms, 16-session poll budget (`driver_polling.h:15-16`). |
| drivers C3 | SIGPIPE on write to an exited CLI | CLOSED | As above. |
| drivers C4 | execvp fallback with the server env | CLOSED | Absolute path required, execve only (`process_posix.cpp:287-288,362-363`). |
| drivers C5 | No wall applied | CLOSED, but see F-C1 | `sessions.cpp:1029-1034,1082-1085`; `engine.cpp:1489-1493`. The wall is applied, but the CLI cannot reach its own home. |
| fable-whole C8 | No AI launched as its own user, in a wall, or at all | PARTLY FIXED | Launch and wall are real. All AIs still run as the server user (no setuid in `process_posix.cpp:336-363`). |
| whole H2 | Shipped app runs drivers on a mock host | CLOSED | `engine.cpp:1468-1470` uses `make_os_process_host()`. |
| drivers H1 | NoCredential bricks the session | CLOSED in library, moot | Cleared by `/restart` (`restart.cpp:77-79`), an account change (`sessions.cpp:912-917`) or `resume_after_sign_in`. But NoCredential is never produced (F-H7). |
| drivers H3 | Prompt over 1 MiB leaves the turn open | CLOSED | Refused before the write, rolled back on failure (`sessions.cpp:1263-1265,1397-1400`). 16 MiB cap (`process_posix.cpp:70`). |
| drivers H5 | Claude background accounting regressed | CLOSED in code; live UNVERIFIED | `adapters.cpp:2232-2361` (task_started, task_updated, task_notification, background_tasks_changed). Tested against v1 fixtures only. |
| drivers H6 / fable M20 | One bad line drops the batch | CLOSED, but see F-H6 | Unparseable lines are skipped one at a time (`sessions.cpp:2412-2416`). Oversized lines now fail the turn instead. |
| drivers H7 | Unsafe fork/exec | CLOSED (deadlock) | argv and envp are built before fork. The child makes only async-signal-safe calls (`process_posix.cpp:291-363`). |
| drivers M1 | Handover in-process only | OPEN | F-M4. |
| drivers M2 | CLI updater not wired | OPEN | `updater_` is only `use()`d and loaded (`sessions.cpp:640,756,893,925`). No check or apply caller. |
| drivers M3 | Whole session JSON rewritten each persist | OPEN | `serialize_session` writes the full transcript and queue (`sessions.cpp:101-126`). 64 MiB cap (`store.h:25`). |
| drivers M5 | Done/Error not matched to turn ID | OPEN | Any JSON-RPC error with any id fails the active turn (`adapters.cpp:2657-2671`). |
| drivers M8 | Group kill skipped once reaped | OPEN | F-M6. |
| drivers M9 | `write_line` has no deadline | PARTLY FIXED | Non-blocking, with a 32 MiB pending cap (`process_posix.cpp:67-82`). There is still no deadline to declare a non-reading CLI stuck. |
| drivers L8 | stderr never captured | OPEN | F-L3. |
| fable-whole M17 / drivers L10 | Driver output can lift the account's hold | OPEN | Any text calls `mark_turn_answered`, which runs `clear_account_credits` and clears `sign_in_held` (`sessions.cpp:2072-2082,2119-2121`). A Quota row works the same way (F-M1). |
| fable-whole M18 | Limit with no reset is stuck down | OPEN | F-H8. |
| fable-whole M19 | Wakes recorded but never sent | OPEN (partly) | The credit-reset wake is sent from the engine tick (`engine.cpp:2448-2453` → `sessions.cpp:2668-2671`). The background-agent wake is not (F-H9). |
| fable-whole H13 | Server runs git unwalled | OPEN, latent here | `run_git_direct` is reached only through `load_instructions_and_room`, which production never calls. |

Not re-checked (outside the driver path, or another reviewer's area): drivers C1, C2, H4, H10, H11, M4, M6, M7, M10, L1, L2, L4, L5, L6, L7, L9; fable-whole M16.

## Counts

Critical 2 · High 9 · Medium 7 · Low 5 (23 findings), plus 2 UNVERIFIED items.
