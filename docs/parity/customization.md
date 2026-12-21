# Principles, customization and toolkit parity

Source review of [v1 73f5e722b](https://github.com/robotgamedevelopers/nexus/tree/73f5e722be593105b259122f5c041f9faf5f77de) against v2 `07f1db52c`. Each row gives the v1 contract and the next v2 implementation or verification step. A named component is evidence of a starting point. No runtime passes are inferred.

## [0. Principles](../ui-spec/00-principles.md)

Compare the [v1 window](https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp), [policy](https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/client/window.star) and [input cases](https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp) with the [v2 engine](../../app/engine/engine.cpp), [shell](../../app/window/window_shell.cpp), [renderer](../../app/window/widget_renderer.cpp) and [presenter](../../app/engine/macos_client_main.mm).

| Section | Contract | V2 evidence and remaining check |
|---|---|---|
| 0.1 | Vanilla workflow and appearance follow current rulings | Replay shipped scenarios through engine and presenter. |
| 0.2 | Principles apply together | Exercise an entire session across disconnect and reopen. |
| 0.2.1 | Same-frame local feedback | Stall sync while typing and scrolling in shell. |
| 0.2.2 | Preserve drafts and pending work | Engine lines 3960–3965 share a submit path. Restore hold, release, edit and cancellation across restart without premature delivery. |
| 0.2.3 | Only actionable notices | Compare [transcript](../../app/window/transcript.cpp) filtering against the kept lines, including reconnect. |
| 0.2.4 | Grey stopped, blue working, red for failure or idle out of credits, hollow cursor for link loss | Renderer has cursor and menu paths. Compare overflow and attempted sends while out of credits. |
| 0.2.5 | Two centred modal types | Apply the [v1 guard](../../tests/window/dialog_guard_scan.cmake) principle to renderer and [secret dialog](../../app/window/secret_dialog.cpp). Check every modal including limit offers. |
| 0.2.6 | Rounded controls and highlights | Inspect clipped selections and corners in rendered frames. |
| 0.2.7 | Overlay starts hidden | Exercise presenter hotkey from cold start. |
| 0.2.8 | Avoid focus theft | Check presenter background updates with another app active. |
| 0.2.9 | Event-driven cues | Compare [audio](../../app/window/terminal_audio.cpp) trigger, fade and ducking on repeated events. |
| 0.2.10 | One press per binding including tabs | Feed repeats through native input. Keep history and menu repeats separately configurable. |
| 0.2.11 | Complete vertical workflows | Verify every advertised shell action reaches a working handler. |
| 0.2.12 | Keyboard access first | Traverse menus and cards without pointer input. |
| 0.2.13 | One Escape per context | Test renderer dismissal, terminal forwarding and overlay hide in order. |
| 0.2.14 | Short copy and bare prompt | Compare shell strings and empty prompt to part 02. |
| 0.2.15 | Behaviour follows form factor | Exercise hardware keyboard and touch layouts beyond the Mac presenter. |
| 0.2.16 | Server owns session decisions | Compare [sync](../../app/sync/server_sync.cpp) replies with optimistic shell state after refusal. |
| 0.2.17 | Output state follows session | Swap tabs with distinct drafts, held bubbles, selection, search, folds and scanner phase. |
| 0.3 | Speaker colours retain meaning | Compare renderer inks and [theme](../../scripts/views/theme.star) overrides for every speaker. |
| 0.4 | Starlark drives behaviour and appearance | Move remaining native constants into [workspace rules](../../scripts/views/workspace.star) and test reload. |
| 0.5 | Personalization survives upgrades | Reopen with changed shipped defaults and a saved layer. |
| 0.5.1 | Data selects defaults | Inventory hardcoded shell values against policy keys. |
| 0.5.2 | AI changes apply live | Trace broker edits through to visible pixels. |
| 0.5.3 | Personal values override shipped rules | Check local precedence after linked rule changes. |
| 0.5.4 | Protect owner decisions | Reconcile extra v2 tool locks separately from mutable defaults. |
| 0.5.5 | Shared builders consume declarations | Compare [UI DSL](../../scripts/views/ui_dsl.star) and renderer modal coverage. |

## [1. Customizing](../ui-spec/01-customizing.md)

Use [v1 bundle tests](../../tests/window/client_bundle_test.cpp) and [layer planner](../../policy/native/src/ui_layer.rs) against the [broker](../../app/broker/ui_tool.cpp), [store](../../app/engine/ui_layer_store.h), [theme](../../scripts/views/theme.star) and [strict fixture differences](../../tests/behaviour/v1-parity/ui/README.md).

| Section | Contract | V2 evidence and remaining check |
|---|---|---|
| 1.1 | Preferences over local layer over applied or packaged rules over defaults | Engine filters remote layer reads. Add negotiated applied client bundle distribution matching [v1](../../src/sync/ui_bundle.h). |
| 1.2 | Separate personal, shipped and server changes | Verify local edits stay private when deploying shared policy. |
| 1.3 | Five tool actions on a window-capable host | Engine wires the host. Check discovery across harnesses and headless refusal. Resolve T01 instructions for store-backed reset. |
| 1.4 | Full root vocabulary and recursive merge | Compare keys individually. V2 recognizes 24 roots versus 60 in the original fixture. Restore unsupported roots with consumers and update C13 and C21. |
| 1.5 | Validate all affected views before publish | Exercise prompt, dashboard and terminal validators together. Reconcile C03 and C20 diagnostics. |
| 1.6 | Live whole changes and silent rollback | Engine lines 3757 onward apply canvas settings. Extend to all consumers and test invalid bundle, concurrent edit and recovery. |
| 1.7 | Ordered audit and repeated undo | Verify store transaction failures, restart and inverse edits across multiple authors. |
| 1.8 | Locked descendants survive parent edits and undo | D02 lists 15 shared locks and 11 additional rules. Preserve protections while resolving the expected listing. |
| 1.9 | Prompt fill, bindings and sound examples | Replay examples through [tool tests](../../app/tests/ui_tool_test.cpp) and observe actual window effects. |
| 1.10 | Fixed limits, paths and timing | Check broker limits and map legacy files to durable store equivalents. |

## [11. Toolkit](../ui-spec/11-toolkit.md)

Use the v1 view and input cases above for behavioural comparison. Verify the v2 software renderer and each platform presenter independently.

| Section | Contract | V2 evidence and remaining check |
|---|---|---|
| 11.1 | Editing chords and text boundaries | Compare [draft editor](../../app/window/draft_edit.h) word, line and grapheme moves. |
| 11.2 | Pointer selection, composition and clipboard | Check [clipboard](../../app/window/prompt_clipboard.h) plus native marked text and drag outside bounds. |
| 11.3 | Focus order and release activation | Exercise shell routing through nested menus and return to prompt. |
| 11.4 | Button styles and states | Compare renderer hover, pressed and disabled states. Exclude modal buttons. |
| 11.5 | Cover, centre, dismiss and restore focus | Compare [popup tests](../../tests/window/test_popups.cpp) with renderer. Arrow keys move only the highlight. Escape cancels the preview and Enter accepts it. |
| 11.6 | Tab strip interactions | Verify [chrome](../../app/window/chrome.cpp) overflow, reordering and close targets. |
| 11.7 | Scroll units and bounds | Compare transcript wheel, keys, touch inertia and scrollbar timing. |
| 11.8 | Dashboard handles page gestures | Test workspace page focus, zoom, scrolling and session shortcut conflicts. |
| 11.9 | Rounded drawing and continuous held outline | Port [cycle fitting](../../src/pending_dash.h) and compare all 64 phases at different sizes. |
| 11.10 | Palette, faces and role metrics | Check theme values through rasterized mixed-script text. |
| 11.11 | HDR and reduced motion | Verify presenter facts affect scanner and animation. |
| 11.12 | Physical keys, modifiers and hotkeys | Check native mapping, repeat suppression and registration failure. |
| 11.13 | Overlay and normal window roles | Verify presenter launch visibility, backdrop, activation and dock behaviour. |
| 11.14 | Terminal key and clipboard translation | Check [terminal](../../app/window/terminal_audio.cpp) receives unconsumed input on each platform. |
| 11.15 | Windows audio output | Verify cue playback and device changes on the Windows backend. |
