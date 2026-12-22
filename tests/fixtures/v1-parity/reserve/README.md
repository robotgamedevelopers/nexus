# v1 parity fixture: nexus_reserve

What v1 (release v1.0.80, `6f6b54693`) answers for every `nexus_reserve` action, as data: `cases.json`, 9 scenarios,
74 steps. Each step is one MCP `tools/call` by one of three invented AIs (alder/101, birch/102, cedar/103) at a fake
clock time, with the exact `isError` and text v1 gives. `verify-v1/` proves the file is v1's behaviour by running it
through v1's own helper with only the clock replaced. The v2 acceptance test is
`tests/behaviour/v1-parity/reserve/`.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

## Where v1's answer comes from

v1's `nexus_reserve` is the Go helper `tools/reserve` (`nexus-reserve mcp-call <server>/reserve/<session> <ai>
<project>`), called by the Claude driver (`drivers/claude/src/reserve.ts:7-12`) and the rpc driver
(`drivers/rpc/nexus_rpc/reserve_tool.py`). The driver turns the helper into the MCP result
(`drivers/claude/src/tool-helper.ts:86-91`): exit 0 is `isError: false` with the helper's stdout as the text (one JSON
line, newline included); any other exit is `isError: true` with stderr, trimmed. The schema is
`drivers/rpc/nexus_rpc/tools.json:440` (enum of the seven actions; slots 1-1024, minutes 1-120, seconds 1-7200,
waitSeconds 0-3600), so the fixture uses only schema-valid arguments.

| Behaviour | Source (main 01058c7a; the same at v1.0.80) |
| --- | --- |
| Answer fields and order: `state`, `pool`, `capacity`, `available`, `your_lease` (`lease`, `expires_unix`, `exclusive`, `slots` only when > 1, `job` only on a job) | `tools/reserve/main.go:70-89`, `:201-203` |
| The pool sentence on every answer | `main.go:80-81` |
| Capacity 1 when no capacity file | `main.go:278-287` |
| Default lease 15 min; `expires_unix` = now + minutes*60 | `main.go:94`, `:164`, `:194` |
| Argument errors (minutes, exclusive, lease, slots) and their order | `main.go:95-123` |
| Expiry: a lease is gone when `expires_unix <= now` | `main.go:124-128` |
| available = capacity - taken, floored at 0; exclusive takes every slot | `main.go:45-51`, `:130-137` |
| acquire: re-acquire returns the same lease unextended; busy (not an error, no your_lease); mode/slot change refused while held | `main.go:142-172` |
| renew / release: no_lease, "no active reservation to renew", token mismatch, released | `main.go:173-197` |
| `set`: grant checked first, then slots 1-1024; answers `configured`; live leases survive a cut | `main.go:304-330` |
| Refusal line for `set` without `reserve.set` | `tools/capabilities/grants.go:89-105` (same words as `tests/policy/refusal_cases.json:19`) |
| Grants file: `<server dir>/tool-grants`, `<ai> <capability>` lines, owner-only regular file | `grants.go:19-55`, `docs/driver-protocol.md:64` |
| Status/acquire with argv, seconds or waitSeconds refused | `main.go:257-259` |
| run/sandbox argument errors | `tools/reserve/run.go:378-394` |
| run: acquire a job lease (1 min, renewed every 15 s), run, release; the answer `{"exit","output","state","truncated"}` (a Go map: keys sorted; `<`, `>`, `&` escaped as `<`, `>`, `&`) | `run.go:451-482`, `:545` |
| No slot within waitSeconds: the line, helper exit 75 (EX_TEMPFAIL), command never started | `run.go:466-479`, `main.go:53-65`, `:348-354` |
| sandbox takes no slot | `run.go:451` |

## Quirks kept on purpose (v1's behaviour, port them)

- A holder's second `acquire` does not extend its lease (`main.go:144-154`).
- `release` of a lease the caller does not hold answers `no_lease`, not an error; `renew` of one is an error.
- A session that holds its own lease cannot `run`: its job's acquire answers busy, so the run is a no-slot even with
  a slot free (`run.go:458` with `main.go:144-147`). The no-slot line then counts that session's own slots as taken.
- An exclusive holder asking `slots: 1` gets its exclusive lease back (`main.go:152` skips exclusive leases).
- `run` with `lease` or `minutes` says "supply argv for a project job" (`run.go:378`).

## Placeholders

`{{pool}}` the pool sentence; `{{t+N}}` clock start + N; `{{lease:X}}` a 32-hex token, bound at its first appearance
and required equal after (in texts and in later args); `{{grants}}` the absolute path of the server's tool-grants
file. A step's `at` is seconds after `clock.start_unix` (1767225600) and holds until changed.

## Not in the fixture (and why)

- waitSeconds > 0 that ends in a slot, job timeout ("project job timed out"), the 15 s job renewal, "caller stopped",
  "the command owns this lease": they need real waiting or two calls at once.
- Wall refusals (protected paths, process-wall env, Landlock ABI < 6, "project overlaps server state"): host and
  sandbox specific; `nexus_sandbox`'s parity card owns the wall.
- Schema-invalid arguments (minutes 0, unknown keys): the MCP client refuses them before v1's helper sees them.
- The helper exit itself is not on the MCP result; `helper_exit` records it, and v1's server log line carries it
  (`nexus-mcp: nexus-reserve run exit 75`, `tool-helper.ts:27-31`).

## The v2 seams (decided for the behaviour test)

v2 at `e7a726da4` has no native `nexus_reserve` on the MCP surface (it bridges to `nova-reserve` with `action`/`args`
only, `app/broker/ssh_github.cpp:1305`), so the test fixes the seams a port plugs into, all of which exist today:

- Clock: `BrokerConfig::clock_ms` as Unix milliseconds; the port takes now = ms / 1000.
- State: the parent of `BrokerDirectory::ai_work_root_base` (v2's `<state_dir>/work`); grants in `<state>/tool-grants`.
- Project for run/sandbox: the caller's own work dir `<ai_work_root_base>/<ai>`.
- Processes: `BrokerConfig::process_runner`; the command is the argv after a `--`, a wall `check` answers
  `backend=landlock abi=6`, any other process fails the step.

## Checking the fixture against v1

On a Linux bench with Go 1.26: `verify-v1/verify.sh <checkout of v1.0.80>`. It copies
`tools/reserve` and `tools/capabilities` to a scratch dir, changes the one `time.Now()` in `operate` to the fake
clock, adds `parity_fixture_test.go`, and runs every step through `call()`; a stand-in `nexus-sandbox` beside the test
binary answers the wall check and runs the fixture's `printf` commands. At v1.0.80 (2026-12-22, hulk, go 1.26.12):
`9 scenarios, 74 steps checked against v1`, PASS.
