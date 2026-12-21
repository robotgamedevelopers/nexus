# Words and messages

Source comparison of [part 02](../ui-spec/02-words.md) against v1 `73f5e722b` and v2 `07f1db52c`.
The v1 references are the [shipped words](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/policy/rules/config.json),
[window rules](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/policy/rules/client/window.star),
[view](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/view.cpp) and
[command tests](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/policy/slash_send_keys.cpp).
Checks below are pending unless described as source comparisons. No runtime tests ran here.

| Part | V1 behavior to preserve | V2 source and next check |
|---|---|---|
| 2.1 | Policy words and matching compiled defaults, one substitution pass | [Theme](../../scripts/views/theme.star) lists tab labels. Provide a matching word catalog and test a partial override against defaults. |
| 2.2 | Signed-out picker and actionable instructions in the originating tab | [Shell](../../app/window/window_shell.cpp#L2029) has a waiting banner. Check the full picker and remove progress-only copy. |
| 2.3 | Mobile lock reason, changing title and retry instructions | [Renderer](../../app/window/widget_renderer.cpp#L774) draws `Nexus Locked`. Match the two-line mobile card, including system prompt and failure. |
| 2.4 | Switch account by email, confirm logout and keep failed drafts | [Command table](../../scripts/views/workspace.star#L33) marks both unavailable. Restore actions. Resolve R124 before changing the invalid logout argument line. |
| 2.5 | Model and effort headings, empty list and alias resolution | [Policy](../../scripts/views/workspace.star#L33) routes both verbs. Check actual menu labels before and after provider discovery. |
| 2.6 | Dirty Archive or Clear question on Command-W, immediate slash close, merge, load and optional new name | [Policy](../../scripts/views/workspace.star#L183) has a Load handler alongside unavailable slash routes. Exercise shortcuts and typed forms independently, including the last session. |
| 2.7 | Enter holds locally, send joins held text and draft, loss restores unsent text with the right count | [Engine baseline](../../app/engine/engine.cpp#L1876) has one submit path. Verify local hold before the outbox, full-limit refusal and reconnect without duplicate sends. |
| 2.8 | File, image and large text chips, progress and paste or upload refusals | [Clipboard route](../../app/window/prompt_clipboard.h) handles text selection. Check each chip and refusal through native paste, including 4 KiB text and the 32 MiB file limit. |
| 2.9 | Exact Details, credits, image copy, agent table and locked usage lines | [Meter](../../app/drivers/meter.cpp#L210) formats weekly usage. Compare rendered lines with [v1 cases](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/driver/usage_card_cases.json), check image fallback and copy, suppress paid usage notices, restore unavailable `/agents`. |
| 2.10 | Routine confirmations stay in logs, failed sends remain visible | Trace [engine](../../app/engine/engine.cpp) notices into [transcript](../../app/window/transcript.cpp) on stop, account change and reconnect. Hide [legacy delivery notices](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/window/test_input.cpp#L14391) on reopen. |
| 2.11 | Find count, loading suffix, no matches and arrows | [Renderer](../../app/window/widget_renderer.cpp#L390) uses ellipses and `Searching...`. Restore history-loading text and test pending versus empty. |
| 2.12 | Private entry, reveal and vault refusal labels | [Secret dialog](../../app/window/secret_dialog.cpp) exists. Check reveal, cancel and failed save without echoing values. Restore the unavailable secrets command. |
| 2.13 | Connecting line, Disconnected card, version refusal, quiet connected state | Check [remote engine](../../app/engine/engine.cpp) on first connection, loss, incompatible versions and empty roster. |
| 2.14 | No stock extension tab, preserve service buffer on refusal | Check [workspace](../../scripts/views/workspace.star) with missing service, missing renderer and disconnected service. |
| 2.15 | Dashboard title, waiting, unavailable and failure lines | [Workspace](../../scripts/views/workspace.star#L137) defaults sprint to Dashboard. Verify page wordmark, substitutions and failure text. |
| 2.16 | Program title or Terminal, centred errors and mobile key row | [Terminal view](../../app/window/terminal_audio.cpp) exists. Enable typed terminal creation and check limits, reopen and WSL failures. |
| 2.17 | Phone Open button, voice feedback and permission text | [Chrome](../../app/window/chrome.cpp#L530) reserves voice space. Verify actual captions, empty tabs and speech errors on phone. |
| 2.18 | Native notification titles and bodies, server override and session action | [Audio cues](../../app/window/terminal_audio.h#L158) cover sound. Check native text and click routing independently on each supported platform. |
| 2.19 | Platform-specific launch errors and window names | Check [Mac launcher](../../app/engine/macos_client_main.mm) and desktop launch paths with a failed hotkey and failed window restart. |
| 2.20 | Desktop `/restart` restarts only the window, invalid commands keep the draft | [V2 policy](../../scripts/views/workspace.star#L65) targets the driver. Separate admin restart from the desktop action and replay the three send keys. |
| 2.21 | Live key names, grouped commands and hidden forms | [Policy](../../scripts/views/workspace.star#L43) marks help unavailable. Restore the sheet and check the new, terminal and merge rows plus exclusions. |
| 2.22 | Uppercase first AI letter, configured labels and local clock words | [Title formatter](../../scripts/views/workspace.star#L137) returns the supplied name unchanged. Check lowercase input and clock/reset labels against the same calendar. |

The malformed `/logout` reply in v1 says “signs out” where R124 specifies “logs out”. The target remains unchanged pending a wording decision.
