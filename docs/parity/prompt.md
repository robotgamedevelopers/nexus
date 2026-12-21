# Prompt entry parity

[Chapter 5](../ui-spec/05-prompt-entry.md) against [v1 defaults][defaults] at `73f5e722b` and the v2 desktop path at `07f1db52c`. Source and test review only. “Build this” in the chapter marks a target where the historical implementation can differ.

**Update at [3323f2afb](../../app/tests/engine_desktop_held_composer_test.cpp).**
The desktop now holds plain text locally, shows a preview, joins paragraphs and restores held and editable text separately.
The test passed on Linux with a mock driver, including two reopens. The comparison below describes the earlier baseline.
The [nudge test](../../app/tests/engine_desktop_nudge_test.cpp) now exercises busy turns and person-only
queue takeover. The renderer wraps the held preview and draws its dashed outline. Finish attachments, rich editing,
cue configuration and provider-specific steering checks.

**Check holding first.** With the shipped policy, type A, Enter, B, Enter. Expect a single local dashed bubble containing `A\n\nB`, an empty editor and zero submissions. Switch sessions, quit and reopen. Empty Enter must now send exactly once. Keep Command-Enter with only a fresh draft as the direct send. Test before and after the server echo.

| Section | v1 behavior and evidence | v2 at the reviewed revision | Next check or change |
|---|---|---|---|
| 5.1 Feedback | [submitPromptKey and promptKey][press] update the local display and request cues on the press. | [submit_active_draft and apply_draft_submission_results][submit] track one submission per session and clear matching text on acceptance. | Simulate a slow link. Show sending immediately, allow the next draft and prevent late acknowledgments from clearing it even when the text matches. |
| 5.2 Layout | [promptWidthFor][width] and the chapter define the inset, state bar and side-by-side or stacked bubbles. | [_session_body][surface] places the transcript and composer in a column. | Add the pending rows and test the half-width boundary, oversized messages, narrow windows and phone insets. |
| 5.3 Box | [prompt_style][defaults] and [view.cpp][box] set 98% width, 81.2 points at one line and growth through eight lines. | [Composer paint][paint] uses PromptLayout clipping and suppresses selection and caret under popups. [Multiline test][multi] exercises the editor. | Measure growth at 1, 8 and 9 lines, wrapped words, focus under menus and caret visibility after resize. Check the 32 KiB v1 editor limit independently of the [256 KiB transport limit][limits]. |
| 5.4 Editing and persistence | [promptCaret][caret], [paste handling][paste] and [hold_draft][model] cover caret, quotes, 4096-byte paste conversion and separate held text. | [WindowShell][shell] handles composition, editing, selection and history. [DraftState][state] stores text, selection and quotes. [Submission][submit] refuses quoted objects and has no separate held field. | Persist holds and attachments per session through handover and restart. Exercise Markdown, caret pulse, plain links, quote editing, 4095/4096-byte pastes and original image bytes through receipt. |
| 5.5 Bubble states | [restore_held][model] prepends a failed send with a blank line. Waiting, sending, unread and read have distinct appearances. | [Dash geometry][dash] has [64-step tests][dashTests]. The [submission path][submit] reports refusals as notices. | Connect geometry to a live held row. Track each send through server echo and read, then force upload and link failures with newer held text. Restore attachments in order. |
| 5.6 Balancing | [balancedSentMaxWidth][balance] measures wrapped paragraphs with a bounded search and cache. | [Transcript layout][transcript] has row and balance-column logic. The AI surface has no held-bubble width calculation. | Share the person-bubble measure across all states. Compare short and long paragraphs, list indent, wide words, zoom and a font change. |
| 5.7 Keys | [prompt_key][policy] and [window input tests][input] cover the locked table, commands, single-press bindings and idle queue wake. [closeShownSession][close] distinguishes archive from last-session clear. | [route_input][route] submits ordinary Enter and Command-Enter directly. Command-Shift-Enter reaches that path for recognized commands. Whitespace returns early in [submit_active_draft][submit]. | Drive all 13 rows from policy using real key events. Include whitespace, ready files, repeated keys, session menu, clear, dirty last session, history, all three command keys and an unrecognized slash path. |
| 5.8 Queue and steering | [Nudge before echo][nudge] counts outstanding sends. [Driver][rpc] serializes Antigravity steers and bounds the parent-tool wait. | [Driver sessions][drivers] support queued prompts and steering. [Desktop steer test][steer] sends a peer steer alongside a queued human prompt. | Test a human take of several unread messages joined oldest first with blank lines, including delayed creation or upload. Require one take, no duplicate turn, no child cancellation and a cosmetic idle nudge when empty. |
| 5.9 Cues | [promptKey][press] selects hold, send or nudge. Clearing content plays discard. | [Audio defaults][audio] include send, nudge and discard. [route_input][route] calls submission without dispatching the press cues. | Add hold and connect one cue per accepted press. Check nudge flash, no extra send on full send, silent repeats, refusals and echoes, and copy on quoted selection. |

[defaults]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/config.json#L111
[press]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L6277
[width]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L11459
[box]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L6233
[caret]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L6644
[paste]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/frame_host.cpp#L3272
[model]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/model.cpp#L135
[balance]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L3447
[policy]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/client/window.star#L1354
[input]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp#L547
[close]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L8888
[nudge]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp#L5794
[rpc]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/drivers/rpc/nexus_rpc/driver.py#L1000
[submit]: ../../app/engine/engine.cpp#L1876
[route]: ../../app/engine/engine.cpp#L3921
[surface]: ../../scripts/views/workspace.star#L410
[paint]: ../../app/window/widget_renderer.cpp#L539
[multi]: ../../app/tests/engine_desktop_multiline_composer_test.cpp
[limits]: ../../app/sync/prompt_outbox.h#L38
[shell]: ../../app/window/window_shell.cpp#L1475
[state]: ../../app/window/transcript.h#L123
[dash]: ../../app/window/transcript.cpp#L292
[dashTests]: ../../app/window/tests/window_tests.cpp#L288
[transcript]: ../../app/window/transcript.cpp#L1622
[drivers]: ../../app/drivers/sessions.cpp#L1422
[steer]: ../../app/tests/engine_desktop_steer_queued_prompt_test.cpp#L130
[audio]: ../../app/window/terminal_audio.cpp#L433
