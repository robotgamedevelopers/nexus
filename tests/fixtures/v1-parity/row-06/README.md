# v1 parity fixture, PORTS row 6: one catalog-refresh rule for all five harnesses

Source: v1.0.72, PR #1733 "Align model catalog refresh triggers across all five harnesses" (commit `91ebbe0de`),
read on main `01058c7a`; the same at release v1.0.80 (`6f6b54693`). v2 home: `app/drivers/adapters.cpp` (`ModelCatalogStore`).

`catalog_cases.json` is v1's own shared corpus `tests/driver/catalog_cases.json` (added by #1733), with times in
milliseconds and the harness list made explicit. All synthetic: invented account names `one`/`two`, model `original`,
a fixed seed instant. Each case is one session start; v1 makes the same refresh decision on every harness.

## The v1 rule (refresh unless all hold)

A session reuses the account's last successful discovery only if all of these hold, else it rediscovers:

1. Same account: the row is per (harness, account). Case "different account".
2. Same refresh generation: the row's `generation` equals the generation the session captured at start, before
   `initialize`. `/update` writes a new `refresh-generation` marker. Case "update before start".
3. Same driver format: the row's `format` equals the driver's (`kCatalogFormat` for Claude, `CATALOG_FORMAT` for RPC).
   A row from an older driver stays as a fallback until discovery succeeds. Case "older driver format".
4. Age in `[0, 24h)`: a clock that went backwards counts as stale. Cases "reuse before expiry", "expire at one day",
   "clock moved back".

Plus: if the generation moved after the session captured it (an `/update` during startup), that session neither
reuses nor writes. It returns the last good model and leaves the row alone, so the next session refreshes. Case
"update during start" (age 86400, but still no refresh).

## Source lines (git show 01058c7a:<path>; the same at v1.0.80)

- `drivers/rpc/nexus_rpc/catalog.py:17` `CATALOG_FORMAT = 1`.
- `drivers/rpc/nexus_rpc/catalog.py:122-127` `current_catalog`: generation == captured, format == CATALOG_FORMAT,
  `0 <= now - checked < 86400`.
- `drivers/rpc/nexus_rpc/catalog.py:130-151` `session_catalog`: `captured != stamp` returns the old first model, no
  write (line 138); new rows carry `generation` and `format` (line 151).
- `drivers/rpc/nexus_rpc/backends.py:1687, 2071, 2682`: codex, acp (grok/antigravity) and muse capture
  `generation()` before `initialize`; `backends.py:2010` the ACP effort sweep uses the same `current_catalog`.
- `drivers/rpc/nexus_rpc/refresh_catalog.py`: `account_catalog` captures before spawning (line 20).
- `drivers/claude/src/discovery.ts:51-66` `sessionModel`: generation captured and current, `format === kCatalogFormat`,
  `0 <= age < 86400_000`; else refresh. `discovery.ts:96` writes `checked`, `generation`, `format`.
- `drivers/rpc/test_refresh_catalog.py:47-81` `test_catalog_refresh_triggers` runs the corpus over codex, muse, grok,
  antigravity; `drivers/claude/test/unit/catalog-cases.test.ts` runs the same corpus over Claude.
- `docs/harness-updates.md:12-20`: the user-facing statement of the rule.

## Not in this fixture

- Grok/Antigravity also refresh when the session advertises changed offerings (`catalog.py` `observed`); #1733 kept
  that as before, and the shared corpus does not cover it.
- The ACP effort-sweep old-format re-sweep (`test_refresh_catalog.py`, "old-format effort sweep") follows rule 3; v2
  keeps efforts inside the catalog row, so rule 3 covers it there.
