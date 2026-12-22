# v1 parity fixture: PORTS row 3 (v1 1.0.72, #1900 and #1841)

PORTS row 3: "Claude: the resume fallback is retired once this process answers a turn; distinct AIs sharing one
Claude project folder on one account are refused; project settings are checked before each launch". v2 home:
`app/drivers/adapters.cpp` (Claude), `app/drivers/wall_spec.cpp` (`--resume`).

Every name, id, path, uid and time here is synthetic. The answers are release v1.0.80's (`6f6b54693`); source lines are at main `01058c7a` (`git show 01058c7a:<path>`),
where the cited code is the same.

## resume-walks.json (driven by tests/behaviour/v1-parity/row-03)

The fallback: when Claude does not know the `--resume` id, the driver starts a new Claude session without
`--resume`, says so, and the open turn's prompt goes to the new session. #1900 retires it once the process started
with `--resume` has answered: after that a missing conversation is an ordinary turn error.

| Case | v1 test (driver.test.ts) | v1 source (drivers/claude/src/driver.ts) |
|---|---|---|
| W1 unanswered resume falls back, prompt replayed | 1116 | 498 `isSessionNotFound`; 1383-1428 `notFound` (wording at 1391); 1431-1437 `resumeLost` |
| W2 answered resume: no new session, no replay, turn errors | 1193 (source result) | 2416-2455 `resultOf` (wording at 2429); 2559-2562 `finish` deletes `args.resume` |
| W3 a replacement process must confirm again | 1165 | 1792-1794 relaunch sets `args.resume = this.session` |
| W4 stopped turn, result says missing: fallback stays | 1142 (missing=true) | 2417-2419, `finish(t, 'stopped', r, lost)` |
| W5 stopped turn, other result: fallback retired | 1142 (missing=false) | 2562 |

User-visible wording (exact):
- fallback notice, code `session-not-found`: `Claude does not know the session <id> in <cwd>; the conversation goes on
  in a new session, without the earlier history` (fix: `nothing to do: the new session is reported next`)
- answered case, code `harness`: `Claude ended the turn with an error (<subtype>): <errors joined by "; ">`
- detection: the error text contains `No conversation found with session ID`

Not walked (v1-only shape): driver.test.ts 1193 source=stream, where the SDK stream itself ends with the error and
the v1 driver process exits 1; v2 runs no separate Claude driver process.

TLA+: models/ClaudeDriver.tla `AnsweredResume`, witness models/witnesses/WDrvAnsweredResume.tla (#1900).

## project-settings.json (data only)

#1841 `drivers/claude/src/project-settings.ts` (1-37) and its test `drivers/claude/test/unit/project-settings.test.ts`
(1-60); wired at `drivers/claude/src/main.ts` `startHarness` and `drivers/claude/src/wall.ts` `wallOptions`
(`projectSettings` protects `<cwd>/.claude`); documented in `drivers/claude/drivers.example` 16-20. The check only runs
when `--setting-sources` selects `project` or `local`; v1's default selects none, which the SDK passes as
`--setting-sources=` with an empty value. Since row 1.13 v2's Claude argv carries that same empty `--setting-sources=`
(with the flag left out, the CLI would load every source), so no settings file loads; only the default case is
observable in v2, and the refusal cases wait for the drivers file's own setting sources to be ported (row 1.16).

## project-folders.json (data only, parked)

#1841 `src/accounts/registry.cpp` 295-309 (`claudeProject`), 451-457 and 541-557 (the check), test
`tests/accounts/accounts_test.cpp` 47-52 (`sample()`) and 369-395 (`claudeProjectFolders`), `drivers/claude/src/wall.ts`
116-118 (`projectStateOf`), `docs/accounts.md` 567-572. Its v2 home is the roster (ais.json / accounts.json
validation), which this push leaves alone, so no test here drives it.
