# v1 parity fixture: nexus_source

v1's `nexus_source` as data, for v2's behaviour test `tests/behaviour/v1-parity/source/`. The answers are release v1.0.80's
(`6f6b54693`). Every citation is to main at 01058c7a (v1.0.73), where the cited files are the same as at v1.0.80.

## Where v1's behaviour lives

| What | Main source |
| --- | --- |
| The handler (the Claude driver): constants, resolve, about, list, read, grep, timeout, dispatch | `drivers/claude/src/house.ts:33-45, 84-330` |
| The same handler for Codex, Grok, Muse and Antigravity (no grep timeout) | `drivers/rpc/nexus_rpc/house_tool.py:81-262` |
| Offered only while the server line names a `source` | `drivers/claude/src/house.ts:530-549` |
| Description and input schema | `drivers/rpc/nexus_rpc/tools.json:996-1039` |
| The shared corpus both drivers answer word for word (27 cases) | `tests/driver/tool_cases.json:26-` ("source"), folder `tests/driver/source_fixture/` |
| v1's own tests of the rest | `drivers/claude/test/unit/house.test.ts:234-273`, `drivers/claude/test/unit/tool-cases.test.ts:67-` |

## Files

- `cases.json`: `shared` points at the shared corpus (reused, not copied: one truth for v1 and v2); `tool` is v1's
  description and input schema; `cases` are 52 more, each with its `cites`. 
- `generate.py`: writes `cases.json`. It first checks v1's own implementation (house_tool.py, on the branch) against
  the 27 shared cases, then answers every extra case with it, so no expected answer is typed by hand except the two
  that only house.ts has (marked `"from": "house.ts"`): the grep timeout and "not offered without a source".
  Run: `python3 -I tests/fixtures/v1-parity/source/generate.py` from the repository root (temp folders only).

## Case format

Each case builds the shared source folder (corpus `fixture`, `outside`, `links`, `large`), applies `setup`
(`write` with `text` / `unit`+`count`+`tail` / `hex`, `mkdir`, `unlink`, `many`), binds the source as `binding` says
(`root`; `link`: through a symbolic link; `gone`: a path not there; `none`: no source named), calls `nexus_source`
with `arguments`, and must answer:

- `want`: this text exactly, not an error;
- `want_shape`: for answers over 64 KiB: line count, byte count, first and last line;
- `error`: an error whose text is exactly this (one line); `error_starts`: one starting with this;
  `error_any`: any error;
- `schema_excluded`: v1's input schema already refuses these arguments, so through MCP any refusal passes (the
  handler's wording is still recorded);
- `within_ms`: the answer comes within that long;
- `offered: false`: `tools/list` leaves `nexus_source` out.

## Coverage, 79 cases (27 shared + 52)

- about: build/version/commit/changes/files lines and `Start at docs/the-code-that-runs-you.md`; build unknown;
  version from NEXUS-SOURCE when the server names none, the server's version winning; first key wins; unknown fields;
  NEXUS-SOURCE missing.
- list: root (no path, empty path), directories marked `/`, byte order, empty directory, a file refused (by its real
  path when reached through a link).
- read: numbered lines (`%6d\t`), offset and limit, the read-on footer, default 400, limit 2000 allowed and 2001
  refused, past the end, empty file, CRLF and no final newline, invalid UTF-8 as U+FFFD, binary (NUL in the first
  8192 bytes; a later NUL is text), no size cap on read, the 1 MiB output cut, a single line over 1 MiB refused.
- grep: `path:line: text`, 300-character cut by code points with `…`, 200-match stop, files over 4 MiB and binary
  skipped and counted, links never walked but a link named as the path read by its real name, regex checked before
  the path, a bad regex, (?i), characters by code, look-around, back-references, a repeat over 1,000, the 2000 ms timeout on catastrophic backtracking.
- refusals: absolute (`/` or leading `\`), `..` segments (either slash), a link leading outside, not in the source,
  source folder gone, unknown or missing action, non-text path, offset/limit not whole numbers from 1, pattern
  missing, empty or not text.

Not covered: the list cut at 1 MiB of names (`house.ts:148-150`), which needs tens of thousands of files.

## Divergence found in v1

The grep timeout (`grep timed out after <ms> ms; narrow the pattern or the path.`, default 2000 ms) is only in the
Claude driver (`house.ts:40-44, 213-256`); the rpc driver's grep (`house_tool.py:192-227`) has no bound. The fixture
takes the Claude driver's behaviour, since it is the one that refuses rather than hangs.
