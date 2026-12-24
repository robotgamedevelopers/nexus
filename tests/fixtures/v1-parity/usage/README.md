# v1 parity fixture: /usage

v1's expected behaviour for `/usage`, taken offline from release v1.0.80 (`6f6b54693`), as data in `cases.json`:
22 `/usage` cases and 10 purchase-command cases (32 in all). The test that drives v2 with it is
`tests/behaviour/v1-parity/usage/`.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

The usage card is locked by the owner (AGENTS.md "The usage card", 2026-12-08). These cases restate it; they do not
change it.

The unbound session with cached quota checks the account prerequisite in `Hub::usageState`.

## Shape of a case

- `harness`, `account` (empty: no account bound), `fallback` (the account has extra usage, credits or G1 credits on).
- `readings`: what v1's hub holds for the account (`Hub::quota_`: window minutes, model, used percent). A Claude or
  Codex lookup line `weekly fable short beyond reset` is held as `(10080,"")`, `(10080,"Fable")`, `(300,"")`;
  Antigravity buckets as `(minutes, modelId)`; Grok and Muse driver `quota` lines as `(minutes, model)`.
- `session`: the session's own usage (context, tokens, cost), which `/usage` never shows.
- `command`: the person's line. `notice`: the exact text of the one answer, `**Usage**` then the card's lines joined
  by `\n`; `null` means nothing is added to the transcript at all. `card`: the notice without the mark.
- `forbidden`: texts no `/usage` answer may contain: no paid-usage notice ("Using API Rate", "Using G1 credits",
  extra usage, credits), no "% left", no meter, context, tokens or cost, no "No usage reported", "No subscription
  bound", "Unavailable" or retry line.

## Where each rule comes from (main 01058c7a, the same at v1.0.80)

| Rule | Cases | Source |
|---|---|---|
| The card is exactly "Usage x% used" on every harness but Claude; Claude "Weekly x% used", then "Fable y% used" only when supplied; nothing more | all | `AGENTS.md:179-197` ("LOCKED: the usage card", items 1-3) |
| Nothing known: nothing drawn at all, the cause only in the server log | `*-no-reading`, `claude-no-weekly`, `claude-fable-without-weekly`, `no-account-session-meter-only` | `AGENTS.md:194-196` (item 4); `policy/rules/server/conversation.star:175-180` (`return []`); `src/sync/hub.cpp:2567`, `:3992-3995` (log "/usage: no usage percentage known, nothing shown") |
| The card's text and the `**Usage**` mark | all with a notice | `policy/rules/server/conversation.star:180` (`"\n".join(["**Usage**"] + lines)`) |
| Claude: weekly is window 10080 with no model; per-model rows follow, sorted by name; 5-hour never shown | `claude-*` | `policy/rules/server/conversation.star:56-68` (`_usage_lines`) |
| Every other harness: the most used window, capped at 100 | `codex*`, `antigravity*`, `grok*`, `muse` | `policy/rules/server/conversation.star:69-71`; `min(100, ...)` at `:61,:67,:71` |
| Percent over 100 is accepted from a driver and capped on the card | `grok-over-100-capped` | `src/driver/protocol.cpp:820` (used_percent up to INT32_MAX); `conversation.star:71` |
| Lookup line to windows | `claude-*`, `codex*` | `src/sync/credit_checks.h:104` (`readUsage`); `src/sync/hub.cpp:3815-3826` (`setVerifiedQuota`: 10080 "", 10080 "Fable", 300 "") |
| Antigravity buckets are windows by model | `antigravity*` | `src/sync/hub.cpp:4011-4024` (`usageLooked`, `reportQuota` per bucket) |
| Extra usage, credits or G1 credits on: the card is unchanged, no paid-usage line | `*-no-paid-notice` | `AGENTS.md:192-193` (item 3: no "Using API Rate" line); `conversation.star:52` ("no ... API-rate line"); the person 2026-12-12 (no paid-usage notice in nexus) |
| Session context, tokens and cost never on the card | `claude-session-meter-never-shown`, `no-account-session-meter-only` | `AGENTS.md:192-193`, `:198-200` (df2dd1a6 #1114 Context/Tokens lines removed); `src/sync/hub.cpp:3944-3955` (handed to policy, unused by `_usage_lines`) |
| No account (or not a subscription): no rows, nothing drawn | `no-account-session-meter-only` | `src/sync/hub.cpp:3891-3897` (`usageState`: rows only for a subscription account of the session's harness) |
| Words after `/usage` ask for nothing else: same answer | `usage-with-words-after` | `policy/rules/server/conversation.star:173-175` |
| Answered by nexus in every state, never sent to the AI | all | `AGENTS.md:165`; `policy/rules/client/window.star:196` (`"/usage": ("server", False)`); `conversation.star:158` |
| Never answers with a wait ("Looking up usage now ...") | `forbidden` | `AGENTS.md:293` (the person 2026-12-07) |
| Purchase commands: one fixed notice, first word lowercased, never handed to the AI | `purchase` | `policy/rules/server/conversation.star:44-47` (`_PURCHASE_COMMANDS`), `:154-155`; `AGENTS.md:178` |

The v1 cases named in `v1_corpus` are the same readings as `tests/driver/usage_card_cases.json` (v1's own locked
corpus, guarded by `tests/server/usage_card_test.cpp`), taken after the server's parse. The rest are edges derived from
`_usage_lines` and the hub as cited.

## Left out, on purpose

- The lookup itself (when it runs, the five-minute rule, the 20 s wait for a running lookup): v1 server timing, not
  the answer's text; v2 has no lookup helper. A port that adds one must keep `AGENTS.md:293`.
- The driver-level `extra_usage` notice ("... is now using paid extra usage ...", `policy/rules/config.json:107`,
  `src/server/driver_messages.cpp:45` at 01058c7a): quiet since v1.0.75 (5696c8466: the driver logs it and shows nothing), and the person ruled it out on 2026-12-12 ("I don't even
  want to see this in nexus"). It is not part of `/usage` and is not a parity target.
- Window 0 (the limit mark a usage-limit stop leaves): its interplay with a running lookup is hub timing.
