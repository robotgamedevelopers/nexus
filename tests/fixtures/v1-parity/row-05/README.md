# v1 parity fixture: PORTS row 5 (toolbox failure surfaced during a held harness call)

PORTS row 5: v1.0.72, PR #1708 (commit `612bdefac`, "Surface toolbox failures while harness calls are still
pending"), roadmap `t-fn-toolbox-loud`. v2 home named by the row: `app/drivers/sessions.cpp` (with the harness
line decoding in `app/drivers/adapters.cpp` and launch flags in `app/drivers/wall_spec.cpp`), A7 `app/broker/`.

Every case in `cases.json` is v1's behaviour at release v1.0.80 (`6f6b54693`); the lines cited are main `01058c7a`'s
(v1.0.73), read with `git show 01058c7a:<path>`, and the cited code is the same at v1.0.80. All names, ids, addresses and tokens in it are invented.

## Sections and their sources

| Section | What v1 does | Source on main 01058c7a (the same at v1.0.80) |
|---|---|---|
| `codex_startup_status` | A Codex `mcpServer/startupStatus/updated` notification (no `id`) for server `nexus` with `status` `failed` fails the turn at once, even while `thread/start` or `turn/start` is unanswered, when no root thread is known yet or when `threadId` is the root's. Cause: `Codex could not load the nexus toolbox: <why>` or, with no why, `Codex could not load the nexus toolbox.`; `<why>` is `error`, else `failureReason`, through `redacted()` (one line, addresses to `[email]`, 24+ token characters to `[redacted]`, 600 characters). Code `harness`, fix `Check the nexus tool server and restart the session.` Other servers, other statuses, children once the root is known, and requests carrying an `id` are passed through. | `drivers/rpc/nexus_rpc/driver.py` 222-230 (`_EMAIL`, `_TOKENISH`, `redacted`), 303-312 (the startupStatus check in `Rpc.read`), 313-314 (cause and fix); tests `drivers/rpc/test_toolbox.py` 12-41 |
| `other_harnesses_ignore_codex_status` | Grok, Muse and Antigravity never fail on that notification. | `driver.py` 307 (`self.harness == "codex"`); `test_toolbox.py` 43-50 |
| `antigravity_executor_error` | An Antigravity reply that opens `agent executor error:` is held, never shown as the AI's words, and fails the turn: at once when it names a refused tool schema or a full `building toolbox:` line has arrived (a chunk may split anywhere), else at the step or prompt end. Refused tool: `Antigravity failed the turn: it refused the nexus tool <name without mcp_nexus_project_>, whose parameter schema is invalid to agy. No turn can run until that tool's schema is fixed.` Other: `Antigravity failed the turn: its agent could not start: <message, whitespace collapsed, 300 characters>`. | `drivers/rpc/nexus_rpc/backends.py` 2294 (`EXECUTOR_ERROR`), 2355-2357 (`TOOLBOX_LINE`, `REFUSED_TOOL`, `SERVED_PREFIX`), 2360-2371 (`executor_failure`), 2380-2416 (`acp_update` said/release/end_step); tests `test_toolbox.py` 60-81, `drivers/rpc/test_driver.py` test_antigravity_toolbox_refusal_fails_the_turn_loudly |
| `antigravity_not_an_error` | A reply that diverges from the error prefix is released as the AI's words. | `backends.py` 2395-2396 |
| `codex_launch` | Codex is started with the nexus MCP server's startup bounded on its own, `mcp_servers.nexus.startup_timeout_sec=15`, beside the unbounded tool deadline (`served.FOREVER` = 2^31-1), for admin and non-admin launches. | `drivers/rpc/nexus_rpc/codex_account.py` 32-34 (`TOOL_STARTUP_SECONDS = 15`), 336, 370, 381; `served.py` 49 (`FOREVER`); test `test_toolbox.py` 52-58 |
| `held_turn` | End to end: the failure reaches the tab while the harness call is still held. The turn ends in error, no AI text is shown, and the tab shows the notice `{AI}'s tools are unavailable. {cause}` (AI name capitalised). A refusal of `session/new` reads `The harness refused session/new: <message>`. | `policy/rules/config.json` 106 (`toolbox_failed`), `src/server/driver_messages.cpp` 23-26 (classification), 122 (Shown, not hidden); `driver.py` 233-237 (`refused`); tests `tests/server/driver_messages_test.cpp` 182-188, 254-255, `test_driver.py` 1423-1432 |
| `toolbox_cause_classes` | Which harness causes count as a toolbox failure (and so get the notice rather than only a red cursor). | `src/server/driver_messages.cpp` 25-26; `tests/server/driver_messages_test.cpp` 182-186 |

## Not in this fixture

The PORTS row's done check also asks for a broker killed during a held call to fail the turn. v1 #1708 does not do
that: its roadmap note (`docs/roadmap.sexp`, `t-fn-toolbox-loud`) lists "mid-turn crashes, broken pipes and hangs
without a failure notification" and Grok/Muse startup as still open. Encoding it here would invent behaviour, so the
fixture keeps to what v1 shipped.
