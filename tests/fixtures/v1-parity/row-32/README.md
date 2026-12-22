# v1 parity, PORTS row 32: a refused live UI edit goes back to whoever made it, and draws nothing

PORTS.md row 32 (v1 1.0.21, 1.0.24; #998, #1041): "A refused live client-policy edit is said back to whoever applied
it, draws nothing on screen, and names the setting". Done check: "A refused edit returns 'setting X: reason' to the
caller and the frame is unchanged". v2 home: A13 `app/starlark/` live reload, S3 `scripts/views/` (theme.star's validator).

Every case is release v1.0.80's (`6f6b54693`), the same as main `01058c7a`'s (v1.0.73), read with
`git show 01058c7a:<path>`; line numbers are at that
commit. Data is synthetic (invented AI names `aria`, `bea`; no hosts, ids or secrets).

## What v1 does (the cited PRs)

- #998 (merge 28b59f37a): the window refuses a bundle whose answer its validator cannot take, keeps the last good
  program, and writes `policy.verdict.json` beside the bundle (`{"bundle": <FNV-1a stamp>, "applied": bool, "why"}`);
  `nexus-policy apply client` waits up to 3 s for it and exits 1 with the window's reason. It also put one line on
  screen (`ui_text.policy_refused`), which #1041 took out.
- #1041 (merge 6fe38bb33): a refusal draws nothing in the person's window (no line, notice, caption or bubble; Glenn,
  2026-12-05: "please don't show me stuff like this", "this goes to the AI who did the request only."). The reason goes
  only to whoever applied the edit: a `nexus_ui` call's own error, or `nexus-policy apply client`'s exit 1. The reason
  names the setting (`readSurface`'s `why`), never the generic list "invalid UI settings, key chord, tab_style,
  prompt_style, ...".

Source lines (01058c7a): `src/window_app.cpp:750-756` (readSurface names the setting), `:505` (scanner_motion),
`:958` (unknown ui_style key), `:1573-1591` (acceptPolicy, refusePolicy: verdict, reject, client log line);
`src/view.cpp:8825-8827` (nothing drawn); `src/server/ui_call.cpp:96-100` (nexus_ui error to the caller);
`policy/native/src/lib.rs:23-65` (verdict file, stamp), `policy/native/src/main.rs:116-142` (apply client);
`AGENTS.md:51-62`, `docs/ui-configuration.md:23-36`. Tests: `tests/window/live_policy_test.cpp:143-203`,
`tests/window/ui_layer_test.cpp:166-176`, `tests/window/test_session_menu.cpp:2264-2284` (refusedPolicyDrawsNothing).

## Files

| File | Cases | What |
| --- | --- | --- |
| `refused-edits.tsv` | 4 | A live edit of one setting that v1 refuses: the caller gets an error that contains `names` and never `never`; nothing changes (layer, theme, generation). |
| `taken-edits.tsv` | 1 | A good edit after the refusals is taken at once, no restart. |
| `refused-bundles.tsv` | 1 | A refused edit of the live bundle itself (v2: a scripts/views module): last good kept, reason names the setting, nothing drawn, the frame unchanged, and the reason goes to no other AI. |
| `v1-only-wording.tsv` | 8 | Exact v1 strings for surfaces v2 has no counterpart to yet (client log line, `nexus-policy apply client` answers, `nexus_ui` error prefix, verdict file and stamps). Data only. |

Case wording: `v1_reason` is v1's exact reason text; the check is v1's own (`has(reason, named)` and not the generic
list), so v2 may word the reason its own way as long as it names the setting.

Mapping to v2: v1's "client bundle" is v2's game tree (`scripts/views/*.star`, A13 live reload); v1's person layer and
`nexus_ui` is v2's `ViewsHost::apply_ui_layer_op` (theme.star `apply_layer_op`); v1's on-screen problem line is v2's
`WindowShell` diagnostic banner; v1's "only to whoever applied it" is checked as "never in another AI's RPC reply".
