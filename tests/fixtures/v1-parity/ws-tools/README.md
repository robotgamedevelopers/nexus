# v1 parity fixture: ws-tools (nexus_sprint, nexus_tools, nexus_go_cache_clean)

What v1 (tag v1.0.80, `6f6b54693`) does for the three passthrough tools, as data: each case is a tool call, the exact
result an AI gets (`isError` and text), and every program the call runs (its argv and the environment names that
matter). The behaviour test that drives v2's MCP surface with these cases is
`tests/behaviour/v1-parity/ws-tools/v1_parity_ws_tools_test.cpp`.

All data is invented: AIs `quill` (not admin) and `marlow` (admin), `wren` (another AI), cards `c1@2`, `c-hook@1`,
host `bench-1`, a fixed clock time. Nothing is secret, and nothing remote or live is used.

## Files

| File | What it is |
|---|---|
| `cases.json` | 74 cases: 34 nexus_tools, 26 nexus_sprint, 14 nexus_go_cache_clean; 8 of the 74 are schema-level |
| `schemas.json` | v1's input schemas for the three tools (`drivers/rpc/nexus_rpc/tools.json`) |
| `expected/*.txt` | exact answers too long for `cases.json` (nexus_tools help, catalog, plays, show, schema) |
| `stubs/` | the stub binaries: `nova-sprint`, `nova-go-cache-clean`, `nexus-sandbox`, `python3.13`, and `stub-log.sh` |
| `build_fixture.py` | how `cases.json`, `schemas.json` and `expected/` were made from v1's source (no build) |
| `validate_v1.py` | checks every case against v1's own helpers built from `6f6b54693` (v1.0.80), run on the stubs |

Rebuild: `python3 -I build_fixture.py <nexus checkout>`. Check against v1: build `tools/sprint`, `tools/toolkit` and
`tools/nova` of `6f6b54693` (`go build -o <dir>/nexus-sprint` and so on), then `python3 -I validate_v1.py <dir>`.

## A case

```json
{"id": "...", "tool": "nexus_sprint", "caller": "quill", "args": {...}, "source": "<main file:lines>; ...",
 "expect": {"is_error": true, "text": "...", "calls": [{"program": "nova-sprint", "argv": [...], "env": {"NAME": "value", "GONE": null}}]}}
```

- `text` is exact; `text_file` names a file in `expected/` instead.
- `calls` lists every stub run, in order: `[]` means nothing may run. In `env`, a value must match and `null` means the
  name must not be set. Names a case does not list are not checked.
- `schema_level: true`: v1's SDK refuses the call against `tools.json` before any helper runs, so only `is_error` (true)
  and "nothing ran" are checked, not the wording.
- `real_time_seconds`: the case waits that long (one case: `gc-timed-out`, 1 s).
- Placeholders in args, text, argv and env: `{workdir}` (the caller's own directory), `{cache}` (a Go build cache:
  a directory named `go-build` whose `README` starts with the go command's mark), `{notcache}` (a directory without
  one), `{fleet_root}` (`<release>/drivers/fleet`), `{bin}` (`<release>/bin`).

## Stubs

Each stub appends `call<TAB>program<TAB>arg...`, one `env<TAB>NAME=value` line for each watched name that is set,
and `end` to `calls.log` beside itself, then answers from its argv. A call with an argv the fixture does not expect
answers `unexpected call` with exit 99. The layout is v1's release tree:

| Path | Stub | Run by (v1) |
|---|---|---|
| `<release>/bin/nova-sprint` | answers by argv; `wake` echoes its standard input | `tools/sprint/main.go` via the `nova-sprint run` service in services.json |
| `<release>/bin/nova-go-cache-clean` | prints the real script's line shapes (`<time> WOULD <cache> N files KKiB unchanged Am`, `<time> WOULD-DONE <host> KKiB age=Am`; CLEAN without `DISK_CLEAN_DRY`) with time `2026-12-15T09:30:00` and `date +%z`, so the zone shows; `DISK_WARN_PCT=1` fails (exit 1), `DISK_CLEAN_AGE_MIN=99999` sleeps 30 s | `tools/nova` (found beside nexus-nova first) |
| `<release>/bin/nexus-sandbox` | `check` passes, `probe` fails (exit 3) | `tools/toolkit/main.go:94-107` (beside nexus-tools) |
| `<release>/drivers/fleet/python/bin/python3.13` | ansible-playbook `--version` and `--list-tasks`; the play `seat` fails (exit 4) | `tools/toolkit/fleet.go:15-57` |

## What v1 does, and where (v1.0.80 `6f6b54693`)

The reference driver is the Claude driver (`drivers/claude/src`); the RPC driver (`drivers/rpc/nexus_rpc`) frames the
same way (`sprint_tool.py`, `tool_helper.py:63-67`, `nova_tool.py:94-99`).

**Result framing.**
- nexus_sprint and nexus_tools: exit 0 gives the helper's standard output as is. Otherwise `isError` and the helper's
  standard error, trimmed (`drivers/claude/src/tool-helper.ts:58-93`).
- nexus_go_cache_clean: `Exit N`, a newline, then the command's output (stdout and stderr in the order written).
  `isError` is set when N is not 0. A call that runs out of time gives `Exit timeout` and the sentence
  `Timed out after N s (the limit), killed: ...`, never a failure (`drivers/claude/src/nova.ts:97-123`). The helper
  never sees timeoutSeconds (`nova.ts:99-108`).

**nexus_sprint** (`tools/sprint/main.go`, `drivers/claude/src/sprint.ts`)
- **Argv.** The verb's words, the arguments, then `--as <caller>`. `help` and `version` get no `--as` (`main.go:54,115-123`).
- **Environment.** Acting verbs get `NOVA_SPRINT_AS=<caller>` and `NOVA_SPRINT_BUS_OWNER=nexus-server`
  (`rehook.go:76-78`, `main.go:403-406`).
- **Standard input.** Only `wake` takes it (`main.go:148-150`).
- **Refused before running.** Any spelling of `--as`, `--`, `--internal*` and stdin for any verb but wake are refused,
  each in its own words (`main.go:51,127-151`). The service verbs run, worker and dash are refused by the driver before
  the helper (`sprint.ts:14,24-25`).
- **Paths.** A path argument must be inside the caller's directory. A relative path is taken from that directory, `~` is
  refused, and the admin's arguments go as given (`main.go:221-311`).
- **Hook in first.** nova-sprint's "hook in first" refusal of the caller's own row goes back with v1's `hookFix`
  paragraph. Nexus runs no hook (`main.go:409-448`). These refusals pass through as is:
  - one naming another AI (`main.go:367-375`);
  - one for hook or unhook (`main.go:418`);
  - one from the work board (`main.go:422,605-607`).
- **Coordinator verb on a worker row.** It is refused in words that name no hook, after `nova-sprint help <verb>` says
  `who: coordinator` (`main.go:429-435,572-588`).
- **Exit status.** A non-zero status is nova-sprint's own, and the text ends `nova-sprint exited N`
  (`main.go:528-532`).
- **Output rewriting.** `next:` hints become the `nexus_sprint` call (`tools/capabilities/hints.go:20-71`). The UNSEEN
  line's fix becomes nexus's (`tools/sprint/unseen.go:18-48`).

**nexus_tools** (`tools/toolkit/main.go`, `help.go`, `answer.go`, `fleet.go`): the answers are v1's embedded assets,
`tools/toolkit/assets`.
- **catalog.** With no tool, name or full, a summary (`answer.go:29-56`). Otherwise rows in the form
  `tool verb — status — nexus — scope — evidence`; with none, `unknown upstream tool or verb` (`main.go:38-63`).
- **help.** With no topic, the whole catalog by family. With a family, its bundled manual (or none), then `In nexus:`
  and its verbs; sprint's manual is read live. With a verb, its manual or its row. Unknown topics are refused with the
  topics there are (`help.go:95-154`).
- **plays, show and schema.** show and schema return a file whole up to 16 KiB, else its head and a note
  (`main.go:66-89`, `answer.go:16-27`).
- **plan and check with tool fleet.** These run the release's fleet controller in a scratch HOME with a fixed
  environment. An unknown play is refused (`fleet.go:15-57`).
- **check and probe with tool sandbox.** These run nexus-sandbox beside the helper, with `PATH=/usr/bin:/bin` only
  (`main.go:94-107`).
- **Anything else.** It is refused, naming every operation (`main.go:110,113-117`).

**nexus_go_cache_clean** (`tools/nova/args.go`, `tools/nova/main.go`)
- **The cache.** It must be an absolute path holding the go command's README. The path is cleaned (a trailing `/`
  goes) and passed as `DISK_CLEAN_CACHE` (`args.go:159-187`).
- **Settings.** dry-run sets `DISK_CLEAN_DRY=1`. ageMinutes, pressedMinutes and warnPercent become
  `DISK_CLEAN_AGE_MIN`, `DISK_CLEAN_PRESSED_MIN` and `DISK_WARN_PCT`, and 0 is passed (`args.go:199-238`).
- **No arguments, UTC.** The command gets no arguments and runs with `TZ=UTC` (`main.go:235-240`).
- **Refusals.** These are one line, `nexus-nova: go-cache-clean: ...`, with exit 2 (`main.go:173-176`).

## Decisions

- **Reference driver.** v1 has several drivers. The Claude driver's framing is the reference, and the RPC driver
  matches it.
- **Schema-level cases.** Cases the SDK refuses by `tools.json` check only that the call is refused and runs nothing.
  v2 may refuse them in its own words.
- **Release layout.** The release tree layout (`bin/`, `drivers/fleet/`) is v1's. v2 must give nexus_tools plan, check
  and probe some equivalent. The test puts the stubs there and points `BrokerDirectory::nova_bin_dir` at `bin/`.
- **The caller's directory.** In v1 the driver gives the helper the AI's own directory (its `--cwd`). The test gives
  v2 `BrokerDirectory::ai_work_root_base` = `<root>/work`, so quill's directory is `<root>/work/quill`.
- **The fleet README.** `show README` (the fleet README) is left out. It holds real fleet addresses. The head-and-note
  rule is covered by `seat` (23,621 bytes).
- **Environment names checked.** The stubs log `NOVA_AI`, v2's own name, but no case checks it. Only the names v1 sets,
  or v1 leaves unset, are checked.
