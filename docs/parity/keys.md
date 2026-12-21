# Keys and commands

Source audit of [10a](../ui-spec/10-keys-behaviour-a.md) and [10b](../ui-spec/10-keys-behaviour-b.md).
The baseline is v1 `73f5e722b`. See the [window policy](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/policy/rules/client/window.star),
[View](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/view.cpp#L8888) and
[command tests](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/policy/slash_send_keys.cpp).
The comparison uses v2 `07f1db52c`. No runtime checks in this audit.

In the table, policy means [workspace.star](../../scripts/views/workspace.star),
engine means [engine.cpp](../../app/engine/engine.cpp#L1812), renderer means
[WidgetRenderer::route_key](../../app/window/widget_renderer.cpp#L989)
and shell means [WindowShell](../../app/window/window_shell.cpp#L1819).

| Section | Vanilla target | v2 evidence and next check |
|---|---|---|
| 10.1 | Position-based Command and Option, editable mac mode, one press per shortcut | Renderer permits Ctrl or Alt outside Mac mode and only guards some repeats. Test PC mapping and held T, H and W. |
| 10.2 | Numbers select, steps wrap, reorder respects groups, zoom and hide apply globally | Policy declares steps and zoom. Drive all bindings through native input with a focused shell. |
| 10.3 | Wrap session menu, copy settings on create, confirm dirty archive or final clear, Load and pickers | Engine calls `bridge_session_switch_intent`. Shell `request_session_archive` asks Archive. Add final clear and verify dirty held text and Load on every AI. |
| 10.4 | Find wins over submit, copy Markdown and quote selections or images | Shell opens Find. Exercise mixed clipboard content and Escape priority in [transcript](../../app/window/transcript.cpp). |
| 10.5 | Click selects, second single click opens sessions, drag within accepted groups | Check shell against desktop click, touch double tap and cancelled cross-group drag. |
| 10.6 | Terminal receives unclaimed keys including Escape. Restore parked shells for 600 seconds, newest 16 | Shell calls `undo_close_tab`. Verify PID, scrollback, order and expiry with a live shell. |
| 10.7 | Sprint takes unclaimed page keys and returns home on reselect | Policy groups sprint under dashboards. Exercise page navigation and held arrows through the actual board. |
| 10.8 | System toggle, quit chord hides, switcher releases focus | [Mac presenter](../../core/window/apple.mm) has overlay hotkey support. Check platform aliases, menu conflicts and Wayland toggle. |
| 10.9 | Touch equivalents plus hardware keyboard on tablets | Desktop renderer alone cannot establish mobile behavior. Exercise phone back, key row, voice and tablet keyboard. |
| 10.10 | Keep the no-key actions in 10.10, session creation human-only | Check policy palette additions against pointer-only actions and the retired session-open tool. |
| 10.11 | Escape undoes provisional changes in one layer, preserving drafts and restoring the original tab and session after menu navigation | Renderer routes several shortcuts before popup handling. Test IME, menu, modal, drag, Find, selection, history and shell in order. |
| 10.12 | Prompt recovers focus after quote, dismiss and secret save | Shell suppresses prompts for menus and secrets. Exercise focus return without stealing an active selection. |
| 10.13 | Each modal admits only its prescribed inputs | Test renderer lock and popup branches with active menus, outside clicks and global hotkey. |
| 10.14 | Hide on blur and give focus back except on handoff | Check Mac presenter on app switch, launch and browser sign-in. Verify each other desktop separately. |
| 10.15 | All 24 vanilla command names | See inventory below. Restore unavailable actions and correct restart first. |
| 10.16 | Three send keys run commands directly, unknown slash words remain prompts | Engine `active_draft_is_slash_command` uses policy. Check all keys with held text, uploads, streaming, signed out and no credits. Preserve 5.7 blank-line joins on hold and failure. |
| 10.17 | Stop stays stopped until the person resumes, preserve held draft and peer mail | Engine calls `stop_by_person` and `blank_slate`. Check idle Enter, person-first resume and no automatic wake across restart. |
| 10.18 | Preserve 10.18 limits across native and remote windows | Add table-driven boundary tests including 32 MiB files, four reads, eight images, 32 restored terminals and voice timeouts. |
| 10.19 | Rate-limit per AI, click opens exact session, withdraw on view | Match v1 `FrameHost::showSession` across two windows. Native delivery and quiet settings remain unverified. |
| 10.20 | Start hidden, recover failed registration, hide without quitting, support windowed launch | [Mac launcher](../../app/engine/macos_client_main.mm#L467) requests overlay hotkey. Check hot reload, failure fallback, restart visibility and quit separately. |

## Typed command inventory

Compare the [router](../../scripts/views/workspace.star) with the [window and server](../../app/engine/engine.cpp).
On the parity branch, 19 of 24 commands have routes. Five still report unavailable. A route can provide only
part of the v1 behavior.

- The new routes are `/help`, `/new`, `/name`, `/agents`, `/quiet`, `/loud`, `/quit`, `/compact`, `/goal`, `/load`, `/merge` and `/close` (including `/close all`).
- `/restart` reloads the window runtime in process. `/quit` exits the independent remote client. A local host that owns the server refuses to quit.
- `/account`, `/logout`, `/secrets`, `/terminal` and `/update` remain unavailable on this path.
- Both `/stop` and `/stop all` act across the selected AI's sessions. Test queued mail, active children and provider delivery separately.

### Original comparison at `07f1db52c`

The counts below describe the preview only.

- Six have corresponding operations. Check `/info`, locked `/usage`, signed-out `/clear`, bare pickers and setters for `/model` and `/effort`, and `/stop`. Accept `/stop all` and the v1 trailing-word behavior. The v2 route limits stop to zero arguments.
- One has the wrong effect. `/restart` must restart only the window. The engine currently stops the AI and calls `restart_driver`.
- Seventeen return unavailable on this path. Wire `/help`, `/account`, `/logout`, `/secrets`, `/quiet` including on and off, `/loud`, `/quit`, `/new [name]`, `/terminal`, `/load`, `/close` and `/close all`, `/merge`, `/name`, `/goal`, `/compact`, `/agents` and `/update`. Policy has a separate `dispatch_composer_command` for Load. Connect it to the desktop input path. Reject `/close confirm` as an invalid argument without closing the session.
- Match the exact account hint for retired `/login`, `/select` and `/switch`. Keep purchase refusals for `/upgrade`, `/extra-usage`, `/buy`, `/billing`, `/subscribe`, `/purchase`, `/top-up` and `/topup`. Verify unrelated words such as `/buyout` remain ordinary prompts.
