# v1 parity fixture: nexus_sandbox

v1's behaviour for `nexus_sandbox` (release v1.0.80, `6f6b54693`) as data: each case is the MCP call's arguments and
the server's context in, and out: whether nova-sandbox runs, its argv, working directory, environment and time limit,
and the tool result's `isError` and exact text. 55 cases, in `cases.json`. All data is synthetic: the AI is
`fixture-ai`, every path is under `/v1parity-fx` (which no host has), and nothing is secret.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

## How v1 answers a call

1. The driver (`drivers/claude/src/nova.ts`, the same as `drivers/rpc/nexus_rpc/nova_tool.py`) takes `timeoutSeconds`
   off (default 10800 s, `tools.json` `timeoutFrom: nexus_fleet`), refuses a request over 1 MiB, refuses when the
   server packaged no sandbox, and runs `nexus-nova mcp-call sandbox <packaged nexus-sandbox> <AI work dir>` with the
   arguments on stdin (`nova.ts:26-31`).
2. The helper (`tools/nova/args.go` `sandboxCommand`, `tools/nova/main.go` `mcpCall`) maps the fields to nova-sandbox
   flags in a fixed order (`--read`... `--write`... `--net-deny` `--net-allow`... `--gpu` `--env`... `--` argv), puts
   `--read <work dir>` first when a run names no read or write, checks every grant against the process wall
   (`NEXUS_WALL_READ` / `NEXUS_WALL_WRITE` / `NEXUS_WALL_DENY`, `tools/nova/wall.go`) and the floor, prepends a
   `--deny` per keep-out, runs in the first write else the first read, applies the root rule to the argv
   (`tools/nova/roots.go`), passes nova-sandbox only HOME/USER/LOGNAME/PATH/LANG/LC_ALL/TMPDIR/TERM and the two wall
   variables (never `SSH_AUTH_SOCK` or `NOVA_*`), and rewrites `next:`/`run: nova-sandbox <verb>` hints as
   `nexus_sandbox {"action":"<verb>"}` (`tools/capabilities/hints.go`). A request it cannot run is one line
   `nexus-nova: sandbox: <why>` and exit 2.
3. nova-sandbox's (`tools/sandbox/main.go`) output and exit pass through unchanged: the command's own status, 2
   malformed, 125 the wall refused, 126 not executable, 127 not found, 128+N killed by signal N.
4. The result is `Exit <code>\n` then the output (stdout and stderr in arrival order), `isError` when the code is not 0
   (`nova.ts:121-123`); a timeout is `Exit timeout\nTimed out after N s (the limit), killed: ...`.

## Format

`cases.json`: `defaults` (ai, workDir, packaged, env, timeoutSecondsDefault), `notes`, and `cases`, each with
`name`, `layer`, `source` (the main lines it comes from), `arguments` (the MCP call's), optional `context`
(`workDir` null = the driver gave none; `env` replaces the default; `packaged`; `bigArg` appends one long argument),
optional `novaSandbox` (what the stand-in answers: `stdout`, `stderr`, `exit`, `timedOut`; absent = it must not run)
and `expect` (`ran`, `argv` after the program, `cwd`, `env` as a set, `envAbsent`, `timeoutSeconds`, `isError`,
`text`; a field left out is not checked).

Layers: `helper` (49) are checked against v1's own code by `v1_fixture_test.go`; `driver` (3: timeout, 1 MiB,
no packaged sandbox) are `nova.ts`'s, read and not run; `schema` (3) are refused by the tool's input schema before the
helper, where the wording is the MCP harness's, so only "refused, not run" is fixed.

## Checked against v1

`v1_fixture_test.go` (build tag `v1parity`) runs every helper and schema case through main's `mcpCall` with a
stand-in runner and the driver's formatting. On amd-2, 2026-12-15, in a `mr31-build` slot:

    cp v1_fixture_test.go <main 01058c7a>/tools/nova/
    cd <main>/tools/nova && V1_PARITY_CASES=<abs>/cases.json go test -tags v1parity -run TestV1ParityFixture -v .
    --- PASS: TestV1ParityFixture   (52 of 55 cases checked against v1)

Again at v1.0.80 (`6f6b54693`), 2026-12-22 on hulk, go 1.26.12: PASS, 52 of 55 cases checked against v1.

The first run caught one wrong expectation, kept as v1's truth: nova-sandbox's malformed line ends
`run: nova-sandbox -h`, and v1's hint filter turns that into `run: nexus_sandbox {"action":"-h"}` (an action the tool
refuses). A v2 port may fix that quirk; if it does, change that one case and say so.

## Not covered

- `check`/`probe`/`help` with `NEXUS_WALL_DENY` set: v1 prepends `--deny` to those verbs too (`withDenies` runs for
  every verb), which nova-sandbox would refuse. Looks like a v1 bug, so it is not pinned here.
- Progress streaming (one MCP progress notification per output line, at most 1024 queued, `nova.ts:37-90`).
- Symlinked grants and wall roots (`main_test.go:345-410`): they need real files; tools/nova's own tests cover them.
- The real nova-sandbox's walls (Landlock, sandbox-exec): the packaged build is the same in v1 and v2.

## Cases

| name | layer | source (main 01058c7a; the same at v1.0.80) |
|---|---|---|
| check-ok-hint-rewritten | helper | tools/nova/args.go:114-123; tools/nova/main.go:241-245; tools/capabilities/hints.go:71-76; tools/sandbox/main.go:382; drivers/claude/src/nova.ts:121-123 |
| check-failed-exit-1 | helper | tools/sandbox/main.go:375-376; drivers/claude/src/nova.ts:123 |
| probe-ok | helper | tools/nova/args.go:114-123; tools/sandbox/main.go:106-114 |
| probe-last-line-no-newline | helper | tools/nova/record.go:145-150 (flush passes a last line with no newline) |
| help-no-topic | helper | tools/nova/args.go:114-123 |
| help-topic-hint-not-mapped | helper | tools/nova/args.go:118-122; tools/sandbox/main.go:95-104; tools/capabilities/hints.go:71-76 (only a bare verb maps) |
| check-empty-output | helper | drivers/claude/src/nova.ts:123 ("Exit N\n" then the output, even when empty) |
| run-cold-default-work-dir | helper | tools/nova/main.go:193-201; drivers/claude/src/nova.ts:26-31 |
| run-cold-default-python | helper | tools/nova/main.go:193-201 |
| run-every-flag-in-order | helper | tools/nova/args.go:124-149; tools/nova/main.go:213 |
| run-named-write-gets-no-default | helper | tools/nova/main.go:196 (default only when no read and no write) |
| run-runs-in-first-read-when-no-write | helper | tools/nova/wall.go:179-194; tools/nova/main.go:213 |
| run-grant-cleaned | helper | tools/nova/wall.go:156-167 (resolvedGrants) |
| run-net-deny-allow-with-default | helper | tools/nova/args.go:137-143; tools/nova/main.go:200 |
| run-env-names-only-agent-and-nova-dropped | helper | tools/nova/args.go:146-148; tools/nova/main.go:26-73,239-248 |
| run-argv-after-dashes-verbatim | helper | tools/nova/args.go:149 (argv after --, flags inside it untouched) |
| run-keep-out-denied-inside-grant | helper | tools/nova/wall.go:169-177; tools/nova/main_test.go:412-455 |
| exit-125-wall-refused | helper | tools/sandbox/main.go:271-298; tools/sandbox/spec.go:334-362; tools/nova/main_test.go:283-293 |
| exit-126-not-executable | helper | tools/sandbox/main.go:285-295; tools/sandbox/spec.go:403 |
| exit-127-not-found | helper | tools/sandbox/main.go:285-297; tools/sandbox/spec.go:399 |
| exit-2-nova-sandbox-malformed | helper | tools/sandbox/main.go:138-147,272-274; tools/sandbox/spec.go:460-475; tools/capabilities/hints.go:17,71-76 (v1 quirk: the 'run: nova-sandbox -h' hint becomes action -h) |
| exit-command-own-status | helper | tools/nova/main.go:8-10,260-264 |
| exit-137-killed-by-signal | helper | tools/sandbox/main.go:250-253 |
| refuse-run-without-argv | helper | tools/nova/args.go:124-126; tools/nova/main.go:173-176 |
| refuse-check-with-argv | helper | tools/nova/args.go:114-117 |
| refuse-probe-with-read | helper | tools/nova/args.go:114-117 |
| refuse-check-with-topic | helper | tools/nova/args.go:114-117 |
| refuse-help-with-net-deny | helper | tools/nova/args.go:113-117 |
| refuse-run-with-topic | helper | tools/nova/args.go:127-129 |
| refuse-nul-byte | helper | tools/nova/args.go:33-40,107-109 |
| refuse-value-over-64-kib | helper | tools/nova/args.go:33-40,107-109 |
| refuse-unknown-action | schema | tools/nova/args.go:151; drivers/rpc/nexus_rpc/tools.json:887-895 (enum: the schema may refuse first, wording then the harness's) |
| refuse-unknown-field | schema | tools/nova/args.go:42-49; drivers/rpc/nexus_rpc/tools.json:889 (additionalProperties false) |
| refuse-read-home-outside-wall | helper | tools/nova/wall.go:246-249; tools/nova/main_test.go:292-330 (the 2026-11-30 incident) |
| refuse-read-root | helper | tools/nova/wall.go:246-249 |
| refuse-write-read-only-root | helper | tools/nova/wall.go:246-249,269 |
| refuse-relative-grant | helper | tools/nova/wall.go:232-234 |
| refuse-dotdot-escape | helper | tools/nova/wall.go:235,246-249 |
| refuse-second-grant-checked | helper | tools/nova/wall.go:266-269 (reads first, then writes; first failure named) |
| refuse-keep-out | helper | tools/nova/wall.go:236-240 |
| refuse-floor-ssh | helper | tools/nova/wall.go:255-257; tools/nova/floor_gen.go |
| refuse-no-wall-named | helper | tools/nova/wall.go:211-219 |
| refuse-no-wall-cold-default | helper | tools/nova/main.go:196-204; tools/nova/wall.go:211-219 (the default is a grant like any other) |
| check-without-wall-runs | helper | tools/nova/wall.go:212-214 (no grant: nothing to hold) |
| refuse-no-work-dir | helper | tools/nova/main.go:196-199; tools/nova/main_test.go:648-652 |
| root-ls-slash | helper | tools/nova/roots.go:185-235,238-255 |
| root-shell-find-slash | helper | tools/nova/roots.go:240-246 |
| root-dotdot-above-own | helper | tools/nova/roots.go:180-184 |
| root-tilde-home | helper | tools/nova/roots.go:121-128,180 |
| root-mdfind-anywhere | helper | tools/nova/roots.go:191-193 |
| root-cd-slash | helper | tools/nova/roots.go:194-207 |
| timeout-given-and-said | driver | drivers/claude/src/nova.ts:98-107,119-123; drivers/claude/src/served.ts:65-73 |
| timeout-not-whole-seconds | schema | drivers/claude/src/nova.ts:101-107; drivers/claude/src/served.ts:65-73 (the schema may refuse first) |
| request-over-1-mib | driver | drivers/claude/src/nova.ts:109-111 |
| no-packaged-sandbox | driver | drivers/claude/src/nova.ts:130-131; tools/nova/main.go:189-191 |
