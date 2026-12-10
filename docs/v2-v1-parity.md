# v2 parity with the v1.0.x point releases

Every fix and behaviour change v1.0.36 to v1.0.52 shipped from `main`, mapped to where the v2 spec states it and to the
v2 code that already does it or the roadmap task that will. Nothing is left unmapped. Before v1.0.36, the v2 spec and
roadmap were synced to v1.0.35 (`docs/design/nexus-2-layers.md`; roadmap rows `v2-wall-broker-hardening`,
`v2-store-v1035-migration`, `v2-availability-and-health`, `v2-agy-g1-credits`, `v2-ended-work`,
`v2-version-and-hello`), and the UI spec to v1.0.43 (rulings R237 to R259).

Spec columns: `UI` is `docs/ui-spec/` (part.section, ruling); `Layers` is `docs/design/nexus-2-layers.md`, section
"v1.0.36 to v1.0.52", by layer. The last column names the v2 code that already covers a fix, or the roadmap task in
`docs/roadmap.sexp` (milestone `v2`) that is still open. Commits are on `main`.

v1.0.53 to v1.0.64 and after (PRs #1138 to #1302, #1051 merged late, and the open #1301) are carried as roadmap rows,
not in the table below: milestone `v2` rows `v2-v1-*` from `v2-v1-stop-blank-slate` on, each naming its v1 PRs, plus
`linux-setup-undo-lines`, `linux-needs-sandbox-first`, `android-links-browser` and the `before-login` area ported from
`main`. Where a later v1 ruling changed a row of this table (row 25's `wonder` at high is now medium, v1 #1217; rows 39
and 44's delivery notice is removed, v1 #1154), the roadmap row says so.

Totals: 53 rows. 31 are already covered in v2 code. 21 are on the roadmap: 20 under nine new `v2` tasks, and one
(row 37) is the post-v2 fleet roadmap carried over from `main`. 1 (row 21) is test infrastructure with no behaviour.
No row is spec only: every behaviour is either in v2 code or has a task.

| # | v1 release, PR, commit | Fix or behaviour change | Spec | v2 code, or roadmap task |
|---|---|---|---|---|
| 1 | v1.0.36, #1106, `fa0780d9` | Compact top tab strip: height 52, pill height 42 | UI 3, R238 | Covered: `app/window/chrome.h` |
| 2 | v1.0.36, #1106, `018d49e2` | Queued-message dashed outline: whole dashes around each bubble's perimeter | UI 5 (pending outline) | Covered: `app/window/transcript.{h,cpp}` |
| 3 | v1.0.36, #1106, `0f421b33` | Codex generated images staged under `<cwd>/incoming/generated/` and shown as inline Markdown | Layers A8 | Covered: `app/drivers/codex_images.cpp` |
| 4 | v1.0.36, #1106, `67b684a1` | macOS persistent "Nexus Local Signer" so privacy grants survive upgrades | Layers A5/A6 | Covered: `core/cmake/macos_signing.cmake` |
| 5 | v1.0.36, #1106, `67b684a1` | Upgrade from ad-hoc signing resets per-folder TCC grants; LaunchAgent names `AssociatedBundleIdentifiers` | Layers A5/A6 | Roadmap `t-v2-macos-tcc-reset` |
| 6 | v1.0.37, #1107, `e3ac8aad` | Cursor stays blue while waiting on `nexus_own`, wakes or a queued retry | UI 6, R239 | Covered: `app/sync/session_cursor.cpp`, `app/sync/models/AppSyncCursor.tla` |
| 7 | v1.0.37, #1114, `df2dd1a6` | Antigravity nudge during a turn preempts quickly, clearing queued work | UI 5.8, R250 | Covered: `app/drivers/sessions.cpp`, `app/drivers/adapters.cpp` (preempt) |
| 8 | v1.0.37, #1114, `df2dd1a6` | Secrets dialog: centred mask, paste then Enter, no confirmation, focus back to prompt | UI 7.7, 7.8, R240 | Covered: `app/window/secret_dialog.{h,cpp}` |
| 9 | v1.0.37, #1114, `df2dd1a6` | `nexus_secrets set` opens the masked dialog in the calling AI's tab | UI 7.7, 10.10, R241 | Covered: `app/window/secret_dialog.h`, `app/window/window_shell.h` |
| 10 | v1.0.37, #1114, `df2dd1a6` | `nexus_session_open` (superseded by row 53) | UI R242, superseded by R267 | Roadmap `t-v2-retire-session-open` (v2 still serves it) |
| 11 | v1.0.37, #1114, `df2dd1a6` | Slash-command notices render below text already shown | UI 4.3.1, 10.15, R243 | Covered: `app/drivers/sessions.h` (`seal_growing_text`) |
| 12 | v1.0.37, #1114, `df2dd1a6` | Antigravity `/usage`: Cloud Code / G1 quota and live `SessionMeter` | UI 2.9, 4.5.2, R244 | Covered: `app/drivers/meter.{h,cpp}` |
| 13 | v1.0.37, #1114, `df2dd1a6` | Knight rider bar capped, grey `+N` overflow pill (width superseded by row 16) | UI 6, R245 | Covered: `app/sync/session_cursor.h`, `app/window/transcript.h` |
| 14 | v1.0.38, #1116, `5f22e58f` | Out of credits clears at once on live `Text`, `Tool` or `ChildAgents` progress | UI 0.2.4, 6.3, R247 | Covered: `app/drivers/sessions.cpp` (`mark_turn_answered`, `clear_account_credits`) |
| 15 | v1.0.38, #1116, `4c4526b9` | Antigravity steers serialised FIFO; refused preempt cleared; quota recovery hardened | UI 5.8, R250 | Covered: `app/drivers/adapters.{h,cpp}`, `app/drivers/models/AppDrivers.tla` |
| 16 | v1.0.39, #1118, `3e38ba32` | Knight rider bar width 2/3, matching AI text | UI 6, R246 | Covered: `app/window/transcript.h`, `game/sprint/dashboard.star` |
| 17 | v1.0.39, #1118, `c78cd691` | Antigravity sub-agent `conversationId` tracking across kill, list and `send_message` | UI 6.4, R251 | Covered: `app/drivers/adapters.cpp` |
| 18 | v1.0.39, #1118, `24b480cb` | Antigravity steers held during parent tool calls; sub-agent MCP never preempted; steered images attached | UI 5.8, R252 | Covered: `app/drivers/adapters.{h,cpp}` (`parent_tools_`, `encode_steer`) |
| 19 | v1.0.40, #1119, `04e6960a` | No prompt caret or selection while a menu or popup is open | UI 5.3, 7.16, R248 | Covered: `app/window/window_shell.h`, `game/views/ui_dsl.star` |
| 20 | v1.0.40, #1119, `7d87f4d2`, `04e6960a` | Antigravity silent wake, peer and post-tool turns complete; whitespace-only replies dropped | UI 4.3.1, R249 | Covered: `app/drivers/adapters.h`, `app/drivers/sessions.cpp` (`seal_growing_internal`) |
| 21 | v1.0.40, #1119, `097a10a4` | Debug `popups_unit` speed-up (tests only, no behaviour) | none needed | none needed |
| 22 | v1.0.41, #1121, `63e052dd` | Antigravity AI overage credits in ACP mode; stale Out verdicts cleared | UI 4.3.9, 6.3, R253 | Covered: `app/drivers/wall_spec.cpp`, `app/drivers/adapters.cpp` (`useAiCredits`) |
| 23 | v1.0.42, #1122, `8e89e925` | Hide mode keeps AI prose visible in peer turns | UI 4.6, 4.7, R254 | Covered: `app/window/transcript.{h,cpp}`, `game/views/ui_dsl.star` |
| 24 | v1.0.42, #1122, `7d701c36` | `text-end` at Grok and Antigravity step boundaries | UI 4.3.1, R255 | Covered: `app/drivers/adapters.cpp` |
| 25 | v1.0.42, #1122, `d52bf581` | Muse sub-agents default to `muse-spark-1.3` at medium, `wonder` to `muse-wonder-1.0` at high | UI 6.4, R256 | Covered: `app/drivers/adapters.cpp` |
| 26 | v1.0.43, #1123, `7bbd9d29` | Blue working cursor from the press out of credits; sibling sessions recover | UI 0.2.4, 6.3, R257 | Covered: `app/sync/session_cursor.cpp`, `app/drivers/sessions.cpp`, `app/window/transcript.h` |
| 27 | v1.0.43, #1123, `bf4c8464` | Adjacent AI reply spacing and heights stable across Command-H | UI 4.3.1, 4.6, R258 | Covered: `app/window/transcript.{h,cpp}` |
| 28 | v1.0.43, #1123, `b5fd88ea` | Unfinished Muse sub-agents settled before `session/resume` | UI 6.4, R259 | Covered: `app/drivers/wall_spec.{h,cpp}` |
| 29 | v1.0.44, #1126, `d25197c2` | Stock `max_subagents` 1024; Muse capacity `min(n + 1, 64)` | UI R260; Layers A8 | Covered: `app/drivers/wall_spec.{h,cpp}` |
| 30 | v1.0.44, #1126, `78d29433` | Up to 1024 child labels, true count beyond | UI 4.5.4, R260; Layers A2/A10 | Covered: `app/drivers/protocol.h`, `app/sync/session_cursor.h` |
| 31 | v1.0.44, #1126, `78d29433` | `/agents` shows Antigravity and Muse children's real model and effort | UI 4.5.4, R260; Layers A8 | Covered: `app/drivers/adapters.cpp`, `app/window/transcript.h`, `game/views/ui_dsl.star` |
| 32 | v1.0.44, #1126, `453d6804` | Passive waits yield to the Out of credits bubble; never block lookups or show working | UI 6, R261; Layers A2/A10 | Covered: `app/sync/session_cursor.cpp`, `app/drivers/sessions.cpp`, `AppSyncCursor.tla` `PassiveWaitYieldsToOutOfCredits` |
| 33 | v1.0.44, #1126, `453d6804`, `3255fe7d` | Credits book applied on cold start, after `/clear` and on swap adoption | UI R261; Layers A2/A10 | Covered: `app/drivers/sessions.cpp` (`apply_credits_book_if_idle`) |
| 34 | v1.0.44, #1126, `3255fe7d` | Parked Antigravity host keeps idle children's role, model and effort | UI R260; Layers A8 | Covered: `app/drivers/adapters.cpp` (`park_antigravity_turn`) |
| 35 | v1.0.45, #1129, `c5d97f19` | `nexus_ssh` private run: one named vault secret to an approved fleet process; output discarded | Layers A3/A7 | Roadmap `t-v2-fleet-vault-job` |
| 36 | v1.0.45, #1129, `777f0431`, `8302ee76` | Any registered fleet member may be chosen per job, in v1 and v2 | Layers A3/A7 | Roadmap `t-v2-fleet-vault-job`; note on `t-fn-remote-exec` |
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
