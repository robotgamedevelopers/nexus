# v1 parity fixture: PORTS row 16

Row 16 (v1.0.21, PRs #948 and #951): Grok and Antigravity run walled whole by nexus-sandbox on Linux, and setup
fetches and verifies the vendors' Linux programs. v2 home: A5 `app/wall/linux.cpp`, `app/drivers/wall_spec.cpp`, setup.

Every case is v1's behaviour at release v1.0.80 (`6f6b54693`); lines at `main` `01058c7a5` (v1.0.73), read with
`git show 01058c7a5:<path>`, where the cited code is the same. Data is
synthetic: invented account names (acct-ember, acct-fern), paths under /srv/nexus-test and /opt/nexus/bin, taken as
already resolved (v1 resolves home and binary with `Path.resolve(strict=True)` first). No secret, credential or host.

`cases.json` groups (46 cases):

| group | cases | what v1 does | source (main 01058c7a5; the same at v1.0.80) |
|---|---|---|---|
| launch | 14 | the argv a Linux Grok/Antigravity start spawns: `nexus-sandbox {ENV} --exec <bin> --read <home> --write ... --net-tcp ... [--exec <wall> --dial-fd N] -- <bin> <args>`; refusals for no wall in the build and for project tools without a dial descriptor; admin is walled too; Grok's version probe never carries the dial | `drivers/rpc/nexus_rpc/account_runtime.py:40-85`, `grok_account.py:141-175, 241-255`, `antigravity_account.py:266-322` |
| walled | 4 | `--env NAME` for each spawn env name except PATH HOME LANG TERM, sorted, inserted after argv[0], only for a nexus-sandbox argv with `--` | `account_runtime.py:45-48, 77-85` |
| mcp | 3 | the project-tools MCP command: `<wall> dial` inside a Linux wall, `/usr/bin/nc -U <socket>` elsewhere; ACP session/new carries it as `{name: nexus_project, command, args, env: []}` | `account_runtime.py:88-104` |
| check | 8 | `driver.check_sandbox`, said before sign-in: missing wall (names where it should be), kernel cannot hold it (first line of `nexus-sandbox check`, else `exit status N`), check timeout (10 s), non-Linux non-Mac, `--no-sandbox` skips | `driver.py:144, 2158-2205` |
| fetch | 17 | `harness_fetch`: platform naming and refusal, Grok 1.0.88 URLs and pinned SHA-256 per Linux arch, Antigravity updater manifest per platform (SHA-512 of the archive, member `antigravity`, kept as `agy`), refusal wording, CLI usage/exit codes, layout `<dir>/<harness>-<version>-<os>-<arch>/<program>` | `drivers/rpc/nexus_rpc/harness_fetch.py:1-17, 36-49, 58-172, 175-192` |

`{ENV}` in an expected argv stands for v1's `walled()` expansion over the env the spawn uses: one `--env NAME` per
name, sorted, except PATH HOME LANG TERM.

Checked against v1 itself, offline: `walled`, `mcp_spec`, `acp_session_params`, `this_platform`, `wall_command` (the
launch shapes) and `check_sandbox` (all 8 cases, with `linux_wall` and `subprocess.run` patched) reproduce every
expected value from main's Python (0 mismatches).

Not covered here (needs a Linux bench, not data): the row's done check, a Grok turn's process tree inside Landlock
with a write outside its home refused (v1: `tools/sandbox/functional_linux_test.go`, `drivers/rpc/test_linux_wall_vendors.py`).
