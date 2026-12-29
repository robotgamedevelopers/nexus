# v2 parity with the v1.0.x point releases

Every fix and behaviour change v1.0.36 to v1.0.73 shipped from `main` (v1 baseline `01058c7a`, release 1.0.73),
mapped to where the v2 spec states it and to the v2 code that already does it or the roadmap task that will
(v2 baseline `ab213fd2`, `origin/v2`). Re-verified 2026-12-15 (F0.4). Where a change could not be proven from
source it is marked UNVERIFIED below, never counted as covered; where neither v2 code nor a roadmap task names
it, it is marked MISSING. Before v1.0.36, the v2 spec and
roadmap were synced to v1.0.35 (`docs/design/nexus-2-layers.md`; roadmap rows `v2-wall-broker-hardening`,
`v2-store-v1035-migration`, `v2-availability-and-health`, `v2-agy-g1-credits`, `v2-ended-work`,
`v2-version-and-hello`), and the UI spec to v1.0.43 (rulings R237 to R259).

Spec columns: `UI` is `docs/ui-spec/` (part.section, ruling); `Layers` is `docs/design/nexus-2-layers.md`, section
"v1.0.36 to v1.0.52", by layer. The last column names the v2 code that already covers a fix, or the roadmap task in
`docs/roadmap.sexp` (milestone `v2`) that is still open. Commits are on `main`.

v1.0.53 to v1.0.64 are carried as roadmap rows, not in the table below (verified per change, 2026-12-15;
see the appendix). The carrier tasks are not all `v2-v1-*`: AI-admin is `v2-ai-admin-choice`, server-before-login
is the `before-login` (`bl-*`/`t-bl-*`) area, and merge work is `v2-merge-*`. Two gaps: v1.0.58 #1206
(inline-math symbol rendering) has no roadmap row; in v2 code it was PARTIALLY IMPLEMENTED at `ab213fd2`
(broad inline `$...$` rendering already drew one symbol anywhere, but the `\gets`, `\leq`, `\geq`, `\neq`
aliases were missing and `\le` corrupted `\leq`) — fixed on branch `aurora/inline-math-1206`, PR #2066; the v1.0.59 store `at_ms` stamp
(`aa0bcece4`, inside #1209; an earlier draft cited a wrong hash, `ca152a164`, which does not exist) has no named row — UNVERIFIED. v1.0.65 to v1.0.73 are mapped in the appendix only.

Totals: 53 rows. 30 are covered in v2 code outright; row 25 is split (spark covered, wonder effort on the
roadmap), so 22 rows have a roadmap half: 21 under ten new `t-v2-*` tasks, and one (row 37) is the post-v2 fleet
roadmap carried over from `main`. 1 (row 21) is test infrastructure with no behaviour.
No row is spec only: every behaviour is either in v2 code or has a task.

| # | v1 release, PR, commit | Fix or behaviour change | Spec | v2 code, or roadmap task |
|---|---|---|---|---|
| 1 | v1.0.36, #1106, `fa0780d9` | Compact top tab strip: height 52, pill height 42 | UI 3, R238 | Covered: `app/window/chrome.h` |
| 2 | v1.0.36, #1106, `018d49e2` | Queued-message dashed outline: whole dashes around each bubble's perimeter | UI 5 (pending outline) | Covered: `app/window/transcript.{h,cpp}` |
| 3 | v1.0.36, #1106, `0f421b33` | Codex generated images staged under `<cwd>/incoming/generated/` and shown as inline Markdown | Layers A8 | Covered: `app/drivers/codex_images.cpp` |
| 4 | v1.0.36, #1106, `67b684a1` | macOS persistent "Nexus Local Signer" so privacy grants survive upgrades | Layers A5/A6 | Covered: `core/cmake/macos_signing.cmake` |
| 5 | v1.0.36, #1106, `67b684a1` | Upgrade from ad-hoc signing resets per-folder TCC grants; LaunchAgent names `AssociatedBundleIdentifiers` | Layers A5/A6 | Roadmap `t-v2-macos-tcc-reset` |
| 6 | v1.0.37, #1107, `e3ac8aad` | Cursor stays blue while waiting on `nexus_own`, wakes or a queued retry | UI 6, R239 | Covered: `app/sync/session_cursor.cpp`, `app/sync/models/AppSyncCursor.tla`; behaviourally pinned by `test_session_cursor_pending_waits` in `app/sync/tests/sync_test.cpp` (the rule) and `app/tests/engine_desktop_waiting_cursor_test.cpp` (from a tool call to the look the window draws; until 2026-12-29 nothing in the app fed the rule) |
| 7 | v1.0.37, #1114, `df2dd1a6` | Antigravity nudge during a turn preempts quickly, clearing queued work | UI 5.8, R250 | Covered: `app/drivers/sessions.cpp`, `app/drivers/adapters.cpp` (preempt); behaviourally pinned by `test_person_steer_preempts_antigravity_mcp_without_cancel` in `app/drivers/tests/drivers_test.cpp` |
| 8 | v1.0.37, #1114, `df2dd1a6` | Secrets dialog: centred mask, paste then Enter, no confirmation, focus back to prompt | UI 7.7, 7.8, R240 | Covered: `app/window/secret_dialog.{h,cpp}` |
| 9 | v1.0.37, #1114, `df2dd1a6` | `nexus_secrets set` opens the masked dialog in the calling AI's tab | UI 7.7, 10.10, R241 | Covered: `app/window/secret_dialog.h`, `app/window/window_shell.h` |
| 10 | v1.0.37, #1114, `df2dd1a6` | `nexus_session_open` (superseded by row 53) | UI R242, superseded by R267 | Roadmap `t-v2-retire-session-open` (the broker answers the name as an unknown tool) |
| 11 | v1.0.37, #1114, `df2dd1a6` | Slash-command notices render below text already shown | UI 4.3.1, 10.15, R243 | Covered: `app/drivers/sessions.h` (`seal_growing_text`) |
| 12 | v1.0.37, #1114, `df2dd1a6` | Antigravity `/usage`: Cloud Code / G1 quota and live `SessionMeter` | UI 2.9, 4.5.2, R244 | Covered: `app/drivers/meter.{h,cpp}` |
| 13 | v1.0.37, #1114, `df2dd1a6` | Knight rider bar capped, grey `+N` overflow pill (width superseded by row 16) | UI 6, R245 | Covered: `app/sync/session_cursor.h`, `app/window/transcript.h` |
| 14 | v1.0.38, #1116, `5f22e58f` | Out of credits clears at once on live `Text`, `Tool` or `ChildAgents` progress | UI 0.2.4, 6.3, R247 | Covered: `app/drivers/sessions.cpp` (`mark_turn_answered`, `clear_account_credits`) |
| 15 | v1.0.38, #1116, `4c4526b9` | Antigravity steers serialised FIFO; refused preempt cleared; quota recovery hardened | UI 5.8, R250 | Covered: `app/drivers/adapters.{h,cpp}`, `app/drivers/models/AppDrivers.tla` |
| 16 | v1.0.39, #1118, `3e38ba32` | Knight rider bar width 2/3, matching AI text | UI 6, R246 | Covered: `app/window/transcript.h`, `scripts/sprint/dashboard.star` |
| 17 | v1.0.39, #1118, `c78cd691` | Antigravity sub-agent `conversationId` tracking across kill, list and `send_message` | UI 6.4, R251 | Covered: `app/drivers/adapters.cpp` |
| 18 | v1.0.39, #1118, `24b480cb` | Antigravity steers held during parent tool calls; sub-agent MCP never preempted; steered images attached | UI 5.8, R252 | Covered: `app/drivers/adapters.{h,cpp}` (`parent_tools_`, `encode_steer`) |
| 19 | v1.0.40, #1119, `04e6960a` | No prompt caret or selection while a menu or popup is open | UI 5.3, 7.16, R248 | Covered: `app/window/window_shell.h`, `scripts/views/ui_dsl.star` |
| 20 | v1.0.40, #1119, `7d87f4d2`, `04e6960a` | Antigravity silent wake, peer and post-tool turns complete; whitespace-only replies dropped | UI 4.3.1, R249 | Covered: `app/drivers/adapters.h`, `app/drivers/sessions.cpp` (`seal_growing_internal`); behaviourally pinned by `test_r249_antigravity_silent_empty_output_and_whitespace_reply_filter` in `app/drivers/tests/drivers_test.cpp` |
| 21 | v1.0.40, #1119, `097a10a4` | Debug `popups_unit` speed-up (tests only, no behaviour) | none needed | none needed |
| 22 | v1.0.41, #1121, `63e052dd` | Antigravity AI overage credits in ACP mode; stale Out verdicts cleared | UI 4.3.9, 6.3, R253 | Covered: `app/drivers/wall_spec.cpp`, `app/drivers/adapters.cpp` (`useAiCredits`) — symbol-verified only; no separate behavioural evidence |
| 23 | v1.0.42, #1122, `8e89e925` | Hide mode keeps AI prose visible in peer turns | UI 4.6, 4.7, R254 | Covered: `app/window/transcript.{h,cpp}`, `scripts/views/ui_dsl.star` |
| 24 | v1.0.42, #1122, `7d701c36` | `text-end` at Grok and Antigravity step boundaries | UI 4.3.1, R255 | Covered: `app/drivers/adapters.cpp` |
| 25 | v1.0.42, #1122, `d52bf581` | Muse sub-agents default to `muse-spark-1.3` at medium, `wonder` to `muse-wonder-1.0` at high (historical v1.0.42 baseline; superseded at v1.0.62, #1217 — current at 1.0.73 is `wonder` at medium) | UI 6.4, R256 | Spark covered: `app/drivers/adapters.cpp`; wonder effort NOT current: v2 `adapters.cpp:930` still returns high — Roadmap `t-v2-muse-fixes` |
| 26 | v1.0.43, #1123, `7bbd9d29` | Blue working cursor from the press out of credits; sibling sessions recover | UI 0.2.4, 6.3, R257 | Covered: `app/sync/session_cursor.cpp`, `app/drivers/sessions.cpp`, `app/window/transcript.h` |
| 27 | v1.0.43, #1123, `bf4c8464` | Adjacent AI reply spacing and heights stable across Command-H | UI 4.3.1, 4.6, R258 | Covered: `app/window/transcript.{h,cpp}` |
| 28 | v1.0.43, #1123, `b5fd88ea` | Unfinished Muse sub-agents settled before `session/resume` | UI 6.4, R259 | Covered: `app/drivers/wall_spec.{h,cpp}` |
| 29 | v1.0.44, #1126, `d25197c2` | Stock `max_subagents` 1024; Muse capacity `min(n + 1, 64)` | UI R260; Layers A8 | Covered: `app/drivers/wall_spec.{h,cpp}` |
| 30 | v1.0.44, #1126, `78d29433` | Up to 1024 child labels, true count beyond | UI 4.5.4, R260; Layers A2/A10 | Covered: `app/drivers/protocol.h`, `app/sync/session_cursor.h` |
| 31 | v1.0.44, #1126, `78d29433` | `/agents` shows Antigravity and Muse children's real model and effort | UI 4.5.4, R260; Layers A8 | Covered: `app/drivers/adapters.cpp`, `app/window/transcript.h`, `scripts/views/ui_dsl.star`; behaviourally pinned by `test_v1044_passive_waits_out_of_credits_and_agents_table` in `app/window/tests/window_tests.cpp` |
| 32 | v1.0.44, #1126, `453d6804` | Passive waits yield to the Out of credits bubble; never block lookups or show working | UI 6, R261; Layers A2/A10 | Covered: `app/sync/session_cursor.cpp`, `app/drivers/sessions.cpp`, `AppSyncCursor.tla` `PassiveWaitYieldsToOutOfCredits` |
| 33 | v1.0.44, #1126, `453d6804`, `3255fe7d` | Credits book applied on cold start, after `/clear` and on swap adoption | UI R261; Layers A2/A10 | Covered: `app/drivers/sessions.cpp` (`apply_credits_book_if_idle`) |
| 34 | v1.0.44, #1126, `3255fe7d` | Parked Antigravity host keeps idle children's role, model and effort | UI R260; Layers A8 | Covered: `app/drivers/adapters.cpp` (`park_antigravity_turn`) |
| 35 | v1.0.45, #1129, `c5d97f19` | `nexus_ssh` private run: one named vault secret to an approved fleet process; output discarded | Layers A3/A7 | Roadmap `t-v2-fleet-vault-job` |
| 36 | v1.0.45, #1129, `777f0431`, `8302ee76` | Any registered fleet member may be chosen per job, in v1 and v2 | Layers A3/A7 | Roadmap `t-v2-fleet-vault-job` (with a related note on the v1-area `t-fn-remote-exec`, not a milestone-`v2` carrier) |
| 37 | v1.0.45, #1129, `106222c1`, `b6767fc5`, `bcd0d57f`, `b40bd321`, `16566f68` | Post-v2 fleet resource model and Sprint v3 plan (roadmap only) | roadmap | Roadmap `post-v2-fleet` (ported) |
| 38 | v1.0.46, #1130, `c54443d1`, `a7842d5d` | Antigravity "Your AI credits balance is too low to continue." is the red account bubble | UI 2.9, R264; Layers A8 | Roadmap `t-v2-provider-notices` |
| 39 | v1.0.47, #1131, `754a0274`, `2cec4c79` | One delivery notice before reply text that arrives while the person's newer message is unconfirmed; `beforePrompt` | UI 2.9, R265; Layers A8 | Roadmap `t-v2-turn-boundary-order` |
| 40 | v1.0.47, #1131, `754a0274` | Queued person corrections go together, in order, at a natural turn boundary | UI R265; Layers A8 | Roadmap `t-v2-turn-boundary-order` |
| 41 | v1.0.47, #1131, `754a0274` | RPC drivers wait for steer acceptance; a refused steer and later ones wait in order | UI R265; Layers A8 | Roadmap `t-v2-turn-boundary-order` |
| 42 | v1.0.47, #1131, `754a0274` | Muse opens the person's input after draining an unrelated background turn | UI R265; Layers A8 | Roadmap `t-v2-turn-boundary-order` |
| 43 | v1.0.47, #1131, `50e97a04` | Codex marks notifications buffered before `turn/steer` as `beforePrompt` | UI R265; Layers A8 | Roadmap `t-v2-turn-boundary-order` |
| 44 | v1.0.47, #1131, `3607f58b`, `7db30dd9` | A delayed reply stays in its session after a tab switch and through a reconnect | UI R265 | Roadmap `t-v2-turn-boundary-order` |
| 45 | v1.0.48, #1132, `e102779c`, `7ca63f08` | `API_KEY` / `*_API_KEY` saves trim surrounding whitespace; others keep their bytes | UI 2.12, 7.8, R266; Layers A3 | Roadmap `t-v2-api-key-trim` |
| 46 | v1.0.49, #1133, `a44ac764` | Driver launcher raises the soft open-file limit to 262144 within host limits | Layers A5 | Roadmap `t-v2-fd-budget` |
| 47 | v1.0.49, #1133, `169ded26` | Regular and private `nexus_ssh` fleet jobs get the same budget on the remote host | Layers A5 | Roadmap `t-v2-fd-budget` |
| 48 | v1.0.49, #1133, `a44ac764` | Codex "application network permission was revoked" kept as its own cause, with a fix | Layers A8 | Roadmap `t-v2-provider-notices` |
| 49 | v1.0.50, #1134, `074d99ef`, `77c4f4ac` | `nexus_bus_status show sessions` lists open tabs, 32 a page | Layers A9 | Roadmap `t-v2-tab-addressing` |
| 50 | v1.0.50, #1134, `074d99ef` | `nexus-<ai>-<id>` and `nexus-<ai>-*` addresses; stale or wrong-owner addresses refused | Layers A9 | Roadmap `t-v2-tab-addressing` |
| 51 | v1.0.50, #1134, `bc7a44fa`, `3c813fc4` | Tab-addressed messages carry a reply address; ordinary envelopes unchanged | Layers A9 | Roadmap `t-v2-tab-addressing` |
| 52 | v1.0.51, #1135, `e0891e70`, `8b4aa275`, `2b54f9dd` | Codex `max_concurrent_turns`: one arrival-ordered budget per account | Layers A8 | Roadmap `t-v2-codex-account-budget` |
| 53 | v1.0.52, #1136, `27dbf9ef`, `a5fdaf04` | Only the person creates sessions; `nexus_session_open` retired; `session-open` skipped as unknown | UI 3.7, 7.16, 10.10, 10.17, R267; Layers A3/A7 | Roadmap `t-v2-retire-session-open` |


## Appendix — re-verification and v1.0.53 to v1.0.73 (F0.4, 2026-12-15)

Method: each row's named v2 file/symbol was grep-checked in this checkout and each roadmap id checked in
`docs/roadmap.sexp`; v1 changes were taken from `git log` between successive release tags on `origin/main`.
Verdicts: VERIFIED (source evidence found), MISSING (no v2 code and no roadmap task names it), UNVERIFIED
(quick source check inconclusive — v2 is a rewrite, so absence of a grep hit is not proof of absence).

### Rows 1 to 53 (v1.0.36 to v1.0.52)

All 53 rows re-verified: every named file and symbol exists, every roadmap task id exists. Totals hold with the row-25 split counted on both sides:
30 covered outright, 22 with a roadmap half, 1 (row 21) test-only. One substantive drift: row 25 says Muse
`wonder` defaults to high; v1 #1217 changed it to medium (recorded in `t-v2-muse-fixes`), but v2 code at this
checkout still says high (`app/drivers/adapters.cpp`, muse-wonder-1.0 line). Thin-evidence row 22 only (settling test: drive a session Out, then feed a 100% quota with fallback and assert the Out clears and the CreditsBook is cleared):
named files/symbols exist but the exact behaviour wording has no literal source hit — counted VERIFIED on the
named symbol, flagged here rather than upgraded silently.

### v1.0.53 to v1.0.64

Every user-visible change maps to a roadmap task (all `:todo` unless noted): #1138 `v2-v1-overdue-timers-one-turn`;
#1139/#1153/#1177 `v2-v1-usage-card-locked` (v2 `format_usage_report` still emits the old R244 card, not the locked `Usage x% used` form — verified in `app/drivers/meter.cpp`); #1141/#1176 `v2-v1-who-children`; #1142 `v2-v1-friend-notes-collapse`;
#1140/#1164 `v2-v1-fable-catalog`; #1146 `v2-v1-held-blank-line`; #1144/#1149/#1150 `v2-ai-admin-choice` (:doing);
#1156 `v2-v1-usage-never-waits` (never-waits half VERIFIED in code — no pending/wait mechanism exists in v2; the carrier still shapes the lookup-end answer); #1154 superseded into `v2-v1-turn-boundary-order`; #1158 `v2-v1-claude-oauth-check`;
#1159/#1185-88/#1191-92 `v2-v1-server-audit-fixes`; #1160 `v2-v1-house-receipt`; #1161/#1199-1202
`v2-v1-install-audit-fixes`; #1162/#1163 `before-login` rows; #1165/#1166/#1180 `v2-v1-kept-host-tool-calls`;
#1167/#1181/#1182 `v2-v1-project-tools`; #1168 `v2-v1-own-release-ended-work`; #1169 `v2-v1-sentence-cut` — MISSING in code (no sentence cut in the wake path); roadmap carrier only;
#1170 `v2-v1-no-self-delivery` (self-send refusal VERIFIED in `app/bus/bus.cpp` + `bus_test`; the `-*` fan-out itself does not exist in v2 addressing, so only the refusal half applies); #1171 `v2-v1-bus-status-both`; #1172 `v2-v1-return-brief`; #1174/#1175/#1184
`v2-v1-child-counts`; #1173/#1178 `v2-v1-antigravity-edges`; #1183 `v2-v1-claude-resume-notfound`;
#1189 `v2-v1-git-grant-close`; #1190 `v2-v1-offduty-goal-order`; #1193/#1195-98 `v2-v1-window-audit-fixes`;
#1204 `v2-v1-reload-after-closed-load`; #1207 `v2-v1-new-terminal-close`; #1209 `v2-merge-close-all-stop`;
#1211/#1217 `v2-v1-muse-fixes`; #1213 `v2-v1-session-model-effort`; #1214 `v2-v1-slash-any-send-key`;
#1219/#1223/#1272 stop set (`v2-v1-stop-blank-slate`, `v2-v1-stop-all-last-tab`, `v2-v1-grey-pip`,
`v2-v1-fresh-drops-declarations`, `v2-v1-stay-stopped`); #1215 `v2-v1-antigravity-verify`;
#1216 `v2-v1-large-pasted-images`; #1222 `v2-v1-tab-wrap`; #1225 `v2-v1-one-selection-dialog`;
#1051 `v2-v1-terminal-undo-close` — NOT covered by v2's generic tab undo-close (no grace period, kept cap, reopen key, or server-terminal rule); roadmap task only; #1242 `v2-merge-keeps-archived`; #1293 `v2-merge-close-all-stop`.
Exceptions: #1206 partially implemented at this baseline (four aliases missing; fix in PR #2066) and the
`at_ms` stamp UNVERIFIED, as noted above; #1155 is CI-only, no behaviour.

### v1.0.65 to v1.0.73

Covered in v2 code: #1298 image quote/Copy Image (`app/window/transcript.{h,cpp}`; its roadmap twin
`t-v2-quote-and-copy-images` is still `:todo`, so roadmap and code disagree — counted covered on code),
#1330 commit guard reads raw commit objects (`app/edges/commit_identity.{h,cpp}`). #1861 was counted
covered here in an earlier draft and is NOT: `wall_spec.cpp`'s only symlink refusal is a staged file write,
while `app/wall/policy.cpp` still resolves a linked root with `realpath` and grants the target — MISSING. On the roadmap: #1295/#1301/#1302 stop and merge set (`t-v2-stop-blank-slate`,
`t-v2-stay-stopped`, `t-v2-stop-all-last-tab`, `t-v2-grey-pip`, `t-v2-stop-clears-harness-later`,
`t-v2-merge-close-all-stop`). Carriers that do not hold on inspection: #1338's cited `t-v2-git-domains`
is about access domains, not a second git host — no carrier, MISSING; #1914's `ios-ssh-edges` is a parked
v1-area row (`:later`), not a v2 task — MISSING; #1708 `t-fn-toolbox-loud` and #1747 `t-fn-parity-images`
are v1-area harness-parity rows, not milestone `v2` rows — cited, port still needed; #1733 has no carrier
(`t-v2-fable-catalog` does not name it) — MISSING. Note: the
`t-v2-stop-clears-harness-later` note still calls v1 #1301 "open"; #1301 is merged in v1.0.65 — the note is stale.

MISSING (no v2 code, no naming task): #1316 lone overdue timed message marked with lateness (the existing task
covers only #1138's two-or-more case); v1.0.69 extra per-AI git routes (`6e32fe0a3`); #1701/#1703 UI bundle
from the server (v2's one-binary design may obsolete the mechanism, but nothing in the tree states that);
#2044 `nexus_child_batch`, #2054 GrokChildBatch model, #2049 per-AI git identity from the launcher, and #1823
sandbox hardening (v2 `app/wall/policy.cpp` keeps `/dev/shm` execute; its `com.apple.SecurityServer` lookup is gone, as in v1).

Settled 2026-12-15 (behaviour-level pass, prompt/session items first; each item checked against the v1
commit and v2 code/tests, not grep alone). VERIFIED: #1846 phone/tablet widths
(`app/window/chrome.cpp:431-447`, pinned in `window_tests.cpp`), #1745 terminal throttles stay out of
recovery (`app/drivers/sessions.cpp:1585-1587`, pinned in `drivers_test.cpp`), and #2048/#2050 turn-args, classified NOT APPLICABLE to the v2 architecture (v1 Python `Turn` args-copy; v2 has no such class, not a tested match). MISSING, with the evidence
that settles it: #1919 (health-timeout still `notReady`, `src/server/ai_health.cpp:614-643`; `who` has only
aggregate pips, no per-tab pip lines), #1313 (no program-label synthesis; `who` shows child counts only,
`app/bus/presence.cpp`), #1322 (session menu is open/close state only, `app/window/window_shell.h`), #1870
(no load/work/archive-flag in `models/SessionLife.tla`), #1837 (fallback credit accounting exists but no
model switch or notice, `app/drivers/meter.cpp`, `sessions.cpp:1586`), #1780 (no shared wake-prompt
vocabulary in `app/drivers`), #1713 (no shared dialog-case fixtures in v2 tests), #1879 (no phone-menu
geometry policy in v2), #1911 (no clock-aware tab layout in `app/window/chrome.cpp:342`), #1909 (no
terminal mouse-report routing in `app/`), #1855 (no mobile-link failure captions), #1860 (no slop/fling
threshold keys in v2 policy; only a hardcoded drag threshold), #1888 (pre-fix return-summary handling in
`tests/server/pass_walk.cpp:234-244`), #1750 (no `UploadOrder` model or staged-file machinery in `app/`),
#2045 (`text`/`text-end` can still emit at turn 0: `app/drivers/adapters.cpp:3011-3021`,
`sessions.cpp:1455,1688`; settle test named: a turn-0 chunk asserting silence), #2046 (no
`nexus_child_batch` in `app/broker/mcp_server.cpp:63-86`; no pip field on session lines), #2051 (v2 always
sends `mcpServers: []`, no child-worker `session/new`), #2052 (no driver-vs-harness error taxonomy in
`app/`), #1773 (no Antigravity MCP ask policy in `app/`), #1900 (resume is a passthrough only,
`sessions.cpp:713,1349`), #1707, #1767 (v2 delegates host-key checking to ssh(1),
`app/broker/ssh_github.cpp:765`), #1786, #1797, #1979, #1731, #1710 (no v1 server-swap/link machinery in
the v2 C++ rewrite), #1777, #1778, #1783 (one fixed 5000 ms bridge deadline, `app/engine/engine.h:59`),
#1764, #1719, #1841. Reconciled against Rowan's `PORTS.md` (branch `rowan/v2-sync-main-1073`, 7a685a257) 2026-12-15: wrong
`at_ms` hash corrected above; #1861, #1338, #1914 and #1733 demoted to MISSING as shown; #1708/#1747
carriers qualified as v1-area rows; #1298 counted covered on code with its roadmap twin still `:todo`.
Rowan also lists behaviour this appendix originally omitted — #1745 and #1750 (settled above), #1445
(fleet play pins, fleet/CI only) and the v1.0.69 stopped-state/friend-note kind commits plus the Prax pin
move: those last two groups are left OPEN here, not re-verified in this pass.
Nothing in this pass is left UNVERIFIED: every former unverified item is now VERIFIED,
MISSING, or NOT APPLICABLE above. v1.0.73 itself is #2058 (deploy-only) plus the release
commit; all other non-behaviour commits in range are release bumps, CI-only, docs/roadmap-only, or test-only.


### Designed divergences (do not port the v1 behaviour)

Settled 2026-12-15 from v2 contracts and design docs, so acceptance does not count these as missing:
(1) Archiving is one-way — no BusEngine call un-archives (`app/bus/bus.h`, `AppBus.tla`
ArchivedStaysArchived); #1242's carrier therefore requires merge sources to STAY archived, and #1204 is
the boundary case (a re-requested session must not be archived by a closed load's late answer), still
`:todo`. (2) Only the person creates sessions; `nexus_session_open` is retired by design (R267) — rows
10/53 are a removal, not a port. (3) Tab addressing is redesigned in v2 (`app/bus/addressing.cpp`):
the v1 `nexus-<ai>-*` fan-out does not exist, so only #1170's self-send refusal half applies.
(4) #2048/#2050 are NOT APPLICABLE (v1 Python `Turn` args-copy has no v2 class). (5) #1156's never-waits
half holds by construction — v2 has no pending/wait mechanism. Not a divergence: #1701/#1703 (server UI
bundle) — the one-binary design may obsolete it, but nothing in the tree states that, so it stays MISSING.
Broker schema: ROADMAP-CARRIED, not a gap — the reduced bridge is the documented interim
(`docs/design/nexus-2-nova-bus-bridge.md`: "The bridge is temporary: A9 replaces nova-bus"), with
`t-v2-a9`/`t-v2-a7` doing and the Starlark native tools carried. `nexus_ask_secret`, which each v1 driver
served, is the broker's in v2 (`app/broker/ask_secret_tool.h`, `SecretService::ask_for_tool`), with v1's words, and
so is `nexus_duty` (`app/broker/duty_tool.h`). The literal tool name `nexus_child_batch` (#2044) was
never specified for v2 and stays MISSING above.

### Pending branches (verdicts above are at baseline `ab213fd2`)

If merged, these retire baseline verdicts: `aurora/inline-math-1206` (PR #2066) covers #1206;
`aurora/who-1919-1313` covers #1313 (program label at the bus surface), #1919 (per-tab pip in
BusEngine::who; the engine-side health producer wiring remains) and #1316 (set time + lone head).
Fixture packs banked on `aurora/fixture-credits-book` (rows 14/26/32/33) and
`aurora/fixture-merge-close` (#1209/#1293/#1302/#1242) against desktop `a631c2152`.

## `/usage` in v2: known differences

v2 looks up a Claude, a Codex and an Antigravity account's usage by v1.0.82's rules (`app/engine/claude_usage.h`,
`app/engine/vendor_usage.h`, `app/engine/models/UsageAsks.tla`). What is not as v1, or not covered:

| What | v1 | v2 |
|---|---|---|
| When the card comes | once the lookup has read, 20 seconds at most (v1.0.82) | at once with what is known, and the same card takes the new figures where it stands (Glenn, 2026-12-28) |
| A paid Personal workspace of Codex (`personal_chatgpt_accounts`) | checked at the sign-in and again at each look | checked at the sign-in alone |
| A Codex look beside a Codex driver of the same home | nothing keeps them apart. Codex may renew a login that is old while it is asked for its limits (not read in Codex's own code): then two programs renew at once, or the look is ended at its time limit before the new login is saved, and the account may ask for a sign-in | the same, as with two Codex tabs of one AI |
| A look's program that starts a child in a session of its own | its process group is ended, the child is not | the same: a look's children are not followed as a driver's are (`app/drivers/ended_work.h`). It opens no turn, so none is known |

## `limit_keeps_out` in v2: a difference on purpose

An entry of ais.json's `limit_keeps_out` that is, or holds, a directory of the AI's own (its project, its memory, its
account's home, its cairns, its temporary directory, or another directory it is given to write in) is a mistake in the configuration.

| What | v1 | v2 |
|---|---|---|
| Such an entry | the AI starts. Its own directory stays readable inside the kept-out place (Claude's driver); for the harnesses that work in `project_shell`, the shell is refused | the AI does not start, on every system, and neither does its sign-in or a look at its usage. Its tab says in one line which entry and which directory contradict each other. Glenn, 2026-12-29: "this is not a real condition. in this circumstance, the AI should fail to load." and "it's a misconfiguration." (`app/wall/kept_out.h`) |
| An entry inside a directory of the AI's own | denied there | the same on macOS. The Linux wall cannot hold a hole in a grant, so the start is refused there |

## `nexus_bus_status` start and restart in v2

As v1.0.80 (`src/server/drivers.cpp` `adminStart`, `adminRestart`), in `app/engine/admin_mend.cpp` and `app/drivers/admin_mend.cpp`, but:

| What | v1 | v2 |
|---|---|---|
| The driver of an AI that is restarted | ended at its first idle point, or at the stop's deadline | ended at once, as the person's `/restart` ends it |
| A message in the turn that ends, not known to be taken in | given to the fresh driver, whatever the harness | the same for Claude and Antigravity. The others say nothing of what they took in, so a message written to them is taken for read |
| `(stalled: no output since ... min)` in the answer | said | not said |
| Muse's sub-agents are told of `nexus_reserve` | yes | not while v2 refuses every call of it |
