# v1 parity fixture: `nexus_roadmap` (card roadmap)

What an AI sees from v1's `nexus_roadmap`, as data: each case is the tool's arguments (and, for path cases, the files
in the AI's project before the call) mapped to the exact MCP result (`isError` and the text) and to the files the call
leaves behind. The source is release v1.0.80 (`6f6b54693`). All data is synthetic (an invented lighthouse project, invented
task ids); nothing is secret or remote.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

The behaviour test that drives v2's MCP surface with these cases is `tests/behaviour/v1-parity/roadmap/`.

## Where v1's behaviour comes from

- `tools/roadmap/call.go:31-86` (`request.result`): action dispatch, `help`/`version` through the CLI's own `run`,
  `example`, the default `source` (`docs/roadmap.sexp`), evidence applied in sorted file-name order, starter page,
  splice, `DRIFT: <areas>`, `DRIFT: the roadmap page is missing`, `Up to date`.
- `tools/roadmap/call.go:88-117` (`mcpCall`): one JSON request on stdin, unknown fields refused, errors on stderr with
  exit 2, output over 4 MiB refused.
- `tools/roadmap/paths.go:25-91` (`fromPaths`): `dataPath`/`pagePath` read through the project's `os.Root`;
  `render` with `pagePath` writes the page and answers `OK: wrote <path> (<n> bytes)\n` (always, even when unchanged);
  `check` never writes; a missing page starts one (render) or is drift (check).
- `tools/roadmap/paths.go:94-127` (`inProject`, `resolveProjectTarget`): relative paths only, no `..`, no symbolic
  link, nothing under `.git`, `.claude` or `.mcp.json` (case-insensitive).
- `tools/roadmap/paths.go:237-269` (`readIn`, `writeIn`): missing file, not a file, over 1 MiB, unwritable.
- `tools/roadmap/main.go:57-60, 96-115, 242-406`: the CLI refusal form, the help banner, verb and `form` topics, the
  version line and the example data.
- `tools/roadmap/roadmap.go:99-107, 690-785` and `sexp.go`: data and page refusal wording.
- `drivers/claude/src/roadmap.ts:7-14` and `drivers/rpc/nexus_rpc/roadmap_tool.py`: the helper runs as
  `nexus-roadmap mcp-call <project>`, the project being the AI's session directory.
- `drivers/claude/src/tool-helper.ts:56-96` and `drivers/rpc/nexus_rpc/tool_helper.py:44-69`: the MCP mapping. Exit 0
  is `{isError: false, text: stdout}`; any other exit is `{isError: true, text: stderr trimmed}` (or
  `Tool helper failed` when empty); a request body over 1 MiB is `Tool request exceeds 1 MiB` before the helper runs;
  the helper's environment is empty but for the `NEXUS_WALL_*` bounds.
- `drivers/rpc/nexus_rpc/tools.json:788-847`: the listed description and input schema (`expected/schema.json`): `action`
  required and one of example, render, check, help, version; `topic` one of example, render, check, form; no other
  fields. Arguments that break it never reach the helper (the five `schema-*` cases); the refusal's wording is the MCP
  SDK's, so only "refused" is fixed for them.

## Files

- `cases.in.json`: the cases as written by hand: name, `cite` (main source lines), `args`, optional `project`
  (`files`, `symlinks`), `expect_files`, `expect_absent`, `note`.
- `cases.json`: the same with each `expect` filled in by v1's helper. This is what the behaviour test reads.
- `inputs/`: data, pages and evidence the cases name. `inputs/derived/` is made by the generator: `page-current.md`
  (render of `page-prose.md`) and `page-drift.md` (the same with its first ✅ turned ❌).
- `expected/`: long expected texts (`<case>.txt`), files a call writes (`<case>.files/<path>`) and `schema.json`.
- `gen_v1_roadmap_fixture.py`: regenerates `cases.json`, `expected/` and `inputs/derived/`.

References inside the JSON: `{"$file": "<path in this directory>"}` is that file's text; `{"$repeat": {"text", "count"}}`
is the text repeated; `{"$expected_text_of": "<case>"}` is that earlier case's expected text; `{"$regex": ...}` (only
`version`: the build's version string) is an ECMAScript pattern the whole text must match; `{project}` in an expected
text is the AI's project directory. `v1_only` cases (one: a session with no project, which a v2 AI never has) are
skipped by the behaviour test.

## Regenerating

Not on the Studio. On a bench, from v1.0.80's `tools/roadmap` and `drivers/rpc/nexus_rpc/tools.json`:

    (cd tools/roadmap && go build -trimpath -buildvcs=false -o /tmp/nexus-roadmap .)
    python3 -I tests/fixtures/v1-parity/roadmap/gen_v1_roadmap_fixture.py \
        tests/fixtures/v1-parity/roadmap /tmp/nexus-roadmap drivers/rpc/nexus_rpc/tools.json

The generator asserts what each path case names (files written, files absent) and records any other file a call
writes, so a change in v1's behaviour shows up as a diff here. Generated 2026-12-15 on amd-2 from 01058c7a
(`nova-roadmap dev`): 57 cases, 51 run through the helper or driver, 5 schema refusals, 1 v1-only. Generated again
2026-12-22 on hulk from v1.0.80: `cases.json`, `expected/` and `inputs/` came out byte for byte the same.

## Cases

| case | isError | text | main source |
|---|---|---|---|
| example | ok | file expected/example.txt | tools/roadmap/call.go:46-48, tools/roadmap/main.go:383-406 |
| help | ok | file expected/help.txt | tools/roadmap/call.go:32-44, tools/roadmap/main.go:96-99, tools/roadmap/main.go:242-272 |
| help-example | ok | file expected/help-example.txt | tools/roadmap/call.go:32-44, tools/roadmap/main.go:108-112, tools/roadmap/main.go:274-307 |
| help-render | ok | file expected/help-render.txt | tools/roadmap/call.go:32-44, tools/roadmap/main.go:108-112, tools/roadmap/main.go:274-307 |
| help-check | ok | file expected/help-check.txt | tools/roadmap/call.go:32-44, tools/roadmap/main.go:108-112, tools/roadmap/main.go:274-307 |
| help-form | ok | file expected/help-form.txt | tools/roadmap/call.go:32-44, tools/roadmap/main.go:104-107, tools/roadmap/main.go:309-381 |
| version | ok | regex | tools/roadmap/call.go:32-44, tools/roadmap/main.go:76-77, tools/roadmap/main.go:85-93, CMakeLists.txt:877-883 (go build with no -ldflags: version is dev) |
| version-with-topic | err | 'topic is only valid with help' | tools/roadmap/call.go:34-37, drivers/claude/src/tool-helper.ts:91 |
| schema-unknown-action | — | schema refusal | drivers/rpc/nexus_rpc/tools.json:788-847 (action enum) |
| schema-missing-action | — | schema refusal | drivers/rpc/nexus_rpc/tools.json (required: action) |
| schema-unknown-topic | — | schema refusal | drivers/rpc/nexus_rpc/tools.json (topic enum), tools/roadmap/main.go:101-102 |
| schema-unknown-field | — | schema refusal | drivers/rpc/nexus_rpc/tools.json (additionalProperties false), tools/roadmap/call.go:95-101 |
| schema-evidence-not-strings | — | schema refusal | drivers/rpc/nexus_rpc/tools.json (evidence additionalProperties string) |
| render-starter | ok | file expected/render-starter.txt | tools/roadmap/call.go:52-54, tools/roadmap/call.go:72-77 |
| render-starter-source | ok | file expected/render-starter-source.txt | tools/roadmap/call.go:52-54, tools/roadmap/call.go:76 |
| render-splice | ok | file expected/render-splice.txt | tools/roadmap/call.go:78-81 |
| render-splice-evidence-order | ok | file expected/render-splice-evidence-order.txt | tools/roadmap/call.go:62-71 |
| render-splice-evidence-one | ok | file expected/render-splice-evidence-one.txt | tools/roadmap/call.go:62-71 |
| render-page-no-markers | err | file expected/render-page-no-markers.txt | tools/roadmap/call.go:78-80, tools/roadmap/roadmap.go:774 |
| render-page-wrong-order | err | file expected/render-page-wrong-order.txt | tools/roadmap/call.go:78-80, tools/roadmap/roadmap.go:774 |
| render-page-marker-shares-line | err | file expected/render-page-marker-shares-line.txt | tools/roadmap/call.go:78-80, tools/roadmap/roadmap.go:694 |
| render-data-hash | err | 'roadmap: file=docs/roadmap.sexp: dispatch macro at byte=23; the file  | tools/roadmap/call.go:58-61, tools/roadmap/sexp.go |
| render-data-done-no-evidence | err | 'roadmap: file=docs/roadmap.sexp done task "t-lamp" has no :evidence;  | tools/roadmap/call.go:58-61, tools/roadmap/roadmap.go |
| render-data-text-on-area | err | 'roadmap: file=docs/roadmap.sexp area "beacon" carries :text; prose li | tools/roadmap/call.go:58-61, tools/roadmap/roadmap.go |
| render-data-empty | err | 'roadmap: file=docs/roadmap.sexp: unbalanced form; input ended at byte | tools/roadmap/call.go:58-61 |
| render-evidence-unknown-task | err | 'roadmap: file=x.sexp entry 1: id "t-lighthouse-keeper" is no node of  | tools/roadmap/call.go:67-71 |
| render-evidence-done-no-evidence | err | 'roadmap: file=x.sexp done task "s-tide" has no :evidence; name the te | tools/roadmap/call.go:67-71 |
| check-up-to-date | ok | 'Up to date' | tools/roadmap/call.go:82-85 |
| check-drift | err | 'DRIFT: beacon' | tools/roadmap/call.go:82-84 |
| check-drift-by-evidence | err | 'DRIFT: beacon, ports' | tools/roadmap/call.go:62-71, tools/roadmap/call.go:82-84 |
| check-missing-page | err | 'DRIFT: the roadmap page is missing' | tools/roadmap/call.go:72-75 |
| check-page-no-markers | err | file expected/check-page-no-markers.txt | tools/roadmap/call.go:78-80 |
| path-render-starter-writes | ok | file expected/path-render-starter-writes.txt | tools/roadmap/call.go:55-57, tools/roadmap/paths.go:64-90 |
| path-render-splice-writes | ok | file expected/path-render-splice-writes.txt | tools/roadmap/paths.go:64-90 |
| path-render-unchanged-still-writes | ok | file expected/path-render-unchanged-still-writes.txt | tools/roadmap/paths.go:84-90 |
| path-render-data-only | ok | file expected/path-render-data-only.txt | tools/roadmap/paths.go:84-87 |
| path-render-page-only | ok | file expected/path-render-page-only.txt | tools/roadmap/paths.go:64-90 |
| path-render-evidence | ok | file expected/path-render-evidence.txt | tools/roadmap/call.go:62-71, tools/roadmap/paths.go:84 |
| path-render-source | ok | file expected/path-render-source.txt | tools/roadmap/call.go:52-54, tools/roadmap/paths.go:84 |
| path-render-source-default | ok | file expected/path-render-source-default.txt | tools/roadmap/call.go:52-54 |
| path-check-up-to-date | ok | 'Up to date' | tools/roadmap/call.go:82-85, tools/roadmap/paths.go:84-87 |
| path-check-drift | err | 'DRIFT: beacon' | tools/roadmap/call.go:82-84 |
| path-check-missing-page | err | 'DRIFT: the roadmap page is missing' | tools/roadmap/paths.go:75-76, tools/roadmap/call.go:72-75 |
| path-both-data | err | 'give each document once: data or dataPath, page or pagePath' | tools/roadmap/paths.go:35-37 |
| path-both-page | err | 'give each document once: data or dataPath, page or pagePath' | tools/roadmap/paths.go:35-37 |
| path-missing-data | err | 'docs/nope.sexp is not in your project: file does not exist' | tools/roadmap/paths.go:239-243 |
| path-data-is-dir | err | 'docs is not a file' | tools/roadmap/paths.go:246-249 |
| path-parent | err | '../outside.sexp: name a file by its path relative to your project, ou | tools/roadmap/paths.go:98-103 |
| path-absolute | err | '/etc/hosts: name a file by its path relative to your project, outside | tools/roadmap/paths.go:98-103 |
| path-dot-git | err | '.git/roadmap.sexp: name a file by its path relative to your project,  | tools/roadmap/paths.go:94-103 |
| path-dot-claude-page | err | '.claude/ROADMAP.md: name a file by its path relative to your project, | tools/roadmap/paths.go:94-103 |
| path-mcp-json-page | err | '.MCP.json: name a file by its path relative to your project, outside  | tools/roadmap/paths.go:94-103 |
| path-symlink | err | 'docs/link.sexp: cannot use a symbolic link in your project' | tools/roadmap/paths.go:110-118 |
| path-page-dir-missing | err | 'out/ROADMAP.md: cannot write it in your project (openat out/ROADMAP.m | tools/roadmap/paths.go:260-264 |
| path-data-over-1mib | err | 'docs/big.sexp exceeds 1 MiB' | tools/roadmap/paths.go:15-16, tools/roadmap/paths.go:250-256 |
| request-over-1mib | err | 'Tool request exceeds 1 MiB' | drivers/claude/src/tool-helper.ts:58-61 |
| path-no-project | err | 'dataPath and pagePath need your project, and this session has none: g | tools/roadmap/paths.go:32-34, drivers/claude/src/roadmap.ts:10-12 |
