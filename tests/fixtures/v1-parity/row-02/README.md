# v1-parity row 2: Antigravity asks nexus for every MCP call

PORTS row 2 (v1.0.72, PR #1773, commit aaaca3caf, merged as 1c5532a21 on main). v2 home:
`app/drivers/wall_spec.cpp` `render_antigravity_settings_json`, which at 2542e007f still puts `mcp(*)` in
`permissions.deny`.

Why: agy 1.5.30 applies the account settings' deny rules to MCP calls before asking the ACP client, so a deny of
`mcp(*)` refused every nexus tool ("Permission denied for mcp(nexus_project/project_shell). Matches user-configured
deny rule."). v1 now denies agy's own tools and makes every MCP call an ask; nexus's ACP permission answer is the wall.

All data is synthetic (invented session and tool-call ids, `example.invalid` URLs, `/tmp/row02/...` paths).

## Files

- `settings.v1.json`: v1's settings.json text, byte for byte: `json.dumps(_SETTINGS dict) + "\n"`, from
  main 01058c7a `drivers/rpc/nexus_rpc/antigravity_account.py` lines 114-129 (`_SETTINGS`; the ask at line 127),
  written to `<home>/.gemini/antigravity-cli/settings.json` at line 280.
- `settings.before-1773.json`: the same before the PR (`mcp(*)` in deny), the negative control; it is what v2 renders
  today.
- `cases.json`:
  - `rule_cases` (9): a call `kind(target)` and agy's verdict under the v1 rules, deny before ask (`expect`), and
    under the pre-1773 rules (`before_1773`). Every `mcp(...)` target, the renamed second server
    `nexus_project_49fd85b9` included, is `ask` (was `deny`); `read_file`, `write_file`, `command`, `read_url`,
    `execute_url` stay `deny`. Rule matching is v1's test helper `rule_matches` (main
    `drivers/rpc/test_antigravity_account.py` lines 21-26: `kind(pattern)`, `*` any run of characters); the
    assertions it mirrors are lines 48-70 and 141-143.
  - `permission_cases` (9): a `session/request_permission` params object shaped like the recorded agy 1.5.16
    fixtures (`drivers/rpc/fixtures/antigravity-1.5.16-subagent-{spawn,cancel,prompt-during}.json`), the
    turn's session, the served tools, and nexus's exact answer from v1.0.80's `project_tools.permission`
    (`drivers/rpc/nexus_rpc/project_tools.py` lines 46-89 at v1.0.80):
    `served-tool-own-session`, `renamed-second-server` (agy's renamed `nexus_project_<8 hex>`, nexus's own server
    since `SERVER_ALIAS`, line 43) and `resume-direct-name` (`mcp_nexus_project_project_shell`) allow;
    `other-server`, `tool-not-served`, `other-session`, `no-session-yet`, `rawinput-differs-from-args` select `deny`
    (reject_once, only that call); `refused-without-reject-option` answers `{"outcome": "cancelled"}`.
- `gen_cases.py`: regenerates `cases.json`; the `expect` answers come from running v1.0.80's own `permission`
  function, not from hand-written values:
  `python3 -I gen_cases.py <this dir> <nexus checkout with tag v1.0.80>`.

## Test

`tests/behaviour/v1-parity/row-02/` drives `render_antigravity_settings_json` and `write_antigravity_room` with this
fixture, and v2's ACP permission answerer (`answer_acp_permission`, `app/drivers/agent_requests.h`, swap row 2.4) with
the permission cases; see its source header for the four checks.
