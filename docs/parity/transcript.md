# Transcript parity

Source review of [part 04](../ui-spec/04-transcript.md) against v1 `73f5e722b` and v2 `07f1db52c`. No tests ran in this review.
V1 references below use the [window][view], [Markdown parser][markdown], [stock policy][policy] and [window tests][tests].
For v2 the decisive path is the [engine projection][engine], [transcript viewport][viewport] and [widget painter][paint].
A helper exercised in isolation still needs a production caller.

## Entries and bubbles

| Section | V1 behavior and evidence | V2 at the reviewed revision and next check |
|---|---|---|
| 4.1 | Five kinds distinguish AI, person, bus, tool and notice. Flags carry continuations, peer origin and special notices. | [Engine][engine] maps three kinds and reconstructs continuation after a notice. Preserve typed bus and tool entries and special flags through storage, sync and reopen. |
| 4.2 | One column per session follows the bottom or anchors a scrolled reader. See `transcriptEdgesAreShared` and `appendsFollowAtTheBottomAndHoldAViewScrolledUp`. | [Large transcript](../../app/tests/engine_desktop_large_transcript_test.cpp) and [scroll](../../app/tests/engine_desktop_transcript_scroll_test.cpp) cover indexed reading. Compare margins, zoom, reflow and tab changes with mixed-height content. |
| 4.3 | Bubble kinds | Check distinct entry types through the live projection, including reconnect. |
| 4.3.1 | Unboxed measured replies join continuations and seal visible streaming text before command output. | [SessionTranscript][viewport] commits the stream before notices. Check ordering through remote reopen, hidden intervening tools, blank chunks, incomplete links, orphan control and actual font widths. |
| 4.3.2 | Right-aligned balanced prompts retain quoted content. See `sentQuoteBalancesWithItsReply`. | [Painter][paint] places text at the column origin. Implement prompt bubble geometry and compare multiline quote and paste layouts. |
| 4.3.3 | Notices can carry expandable details and account labels. See `detailNotice` in [view][view]. | Command notices reach the viewport as text. Preserve detail boundaries and test expand, collapse and copy. |
| 4.3.4–4.3.6 | Local problem and failed sign-in captions clear on the next applicable key. The cut caption counts omitted and given bytes at 32 KiB. | Exercise each through [WindowShell][shell]. Check key order, per-tab dismissal, UTF-8 counts, scrolling and absence from durable history. |
| 4.3.7–4.3.9 | Switches and compactions stay visible. Merge and close-all markers keep distinct words. Credits follow the account across sessions. See `compactionRunIsOneBubble` and `outOfCreditsBubbleShowsInHideMode`. | [Viewport][viewport] exempts compaction from kind filtering. Restore special rendering and test repeated compaction, account switch, sibling recovery and passive waits in both modes. |
| 4.3.10 | Visible bus bubbles show sender and complete body. See `namedBusBubbles` and `busMessagesShowWhole`. | A peer bit on a person prompt cannot supply the full presentation contract. Carry sender and body separately, including held mail released after Stop. |
| 4.3.11 | Group consecutive tools. Show the last three by default, apply previews and prefixes, clip whole characters, keep HTTP links and quote every line on double-click. See `toolLinesShowLinks` and `aDoubleClickOnAWorkGroupQuotesEveryLine`. | Local append and filter helpers exist. Route typed tool output through [engine][engine], group before painting, and test more than three lines with hidden prefixes and a clipped URL. |
| 4.3.12 | Active goal appears immediately above scrolling content without taking pointer events. See `goalShowsOnThePress`. | Check the selected session's goal across two tabs. Add the fixed overlay, ellipsis and hit-through test to the desktop path. |

## Markdown and pictures

| Section | V1 baseline | V2 gap or check |
|---|---|---|
| 4.4 | Markdown | Compare parsed structures with on-screen layout, selection and copy. |
| 4.4.1 | Heading levels and styled emphasis. [Parser][markdown] emits literal `────` for thematic breaks. | [Viewport][viewport] recognizes headings. Compare emphasis and heading metrics. Render a full-width rule within the available message width. |
| 4.4.2–4.4.3 | Inline code chips and unboxed code blocks with hanging indentation. | Backticks are stripped in projected text and [painter][paint] fills code rows. Restore styling, whitespace, copy and wrapped indentation. |
| 4.4.4–4.4.5 | Quotes have a decorative bar and lists have hanging marker gutters. | Projection inserts a bar and text markers. Check nested lists, wrapped rows, prompt quotes and exclusion of decoration from Find. |
| 4.4.6 | Tables size columns, preserve cell alignment and allow cell quoting. | Line parsing lacks a cell layout. Add table geometry shared by paint, selection, copy and Find. |
| 4.4.7 | Only HTTP and HTTPS links open, including eligible autolinks and tool URLs. | Verify parser destinations reach clickable spans, keyboard navigation and safe plain-text fallback in the actual viewport. |
| 4.4.8 | Outside tables an absolute path can fetch a server-checked reply image. See [file checks][file], [server tests][image-test] and `replyImagesShowThroughTheServer`. | Absolute paths can reserve space with preloaded dimensions. [Painter][paint] draws a rounded rectangle. No production caller of `preload_reply_image` found. Wire retrieval, decode and pixels, then verify copy and quote retain originals. |
| 4.4.9 | Sent pictures sit above the person's text. | Verify attachments survive submit, acknowledgment and reopen with the correct prompt and cache eviction. |
| 4.4.10 | [Parser][markdown] replaces 17 single-command inline aliases such as `$\to$`. | Limit replacements to the 17 v1 aliases. Test unsupported expressions, literal currency, code and original Markdown copy separately. |

[Workspace-relative reply images](../roadmap.sexp#L319) are an additional v2 requirement. V1 shows relative references as text.
Use the same 816 × 360 PNG by absolute path and by `./work/VirtualGo-triangle.png`. Verify visible pixels while streaming
and on reopen. Check the ninth-image notice, missing session, refusal, failed decode and workspace escape independently.

## Cards, filtering and interaction

| Section | V1 behavior and evidence | V2 gap or check |
|---|---|---|
| 4.5 | Data cards | Verify each command result in the session that requested it. |
| 4.5.1–4.5.2 | Legacy cost reports remain readable. Current [usage policy][usage] shows only known percentages used. See `usageReportBubble` and `usageCardDrawsTheLockedLines`. | [Viewport][viewport] strips the marker and aligns balances. Compare unknown, Claude weekly plus model, single-row and old transcript cases with [server tests][usage-test]. |
| 4.5.3 | Session info renders titled sections with aligned labels. | Add structured notice layout and malformed-card fallback to [painter][paint]. |
| 4.5.4 | Agents include the parent and group children by effective model and effort. [Muse wonder][muse] defaults to medium. | The baseline used high. Follow-up `32ffd6121` restores medium in the [adapter](../../app/drivers/adapters.cpp#L963). Test explicit overrides, parked children, table totals and counts beyond 1,024 labels. |
| 4.5.5 | Bare name gives one answer without renaming. | Check the command through sync in both visibility modes and compare the rendered card after reopen. |
| 4.6 | Stock hide mode suppresses bus and tools and retains peer AI prose. Explicit fold keeps only a final peer question. See `peerTalkStockShowsProseAndHidesBusAndTools` and `hideModeKeepsTheTopEntryInPlace`. | [Server filter][filter] projects snapshots and deltas. Verify hidden transcript content stays on the server under Command-H, including folded peer traffic, hidden bus entries and raw tool details. Test unmarked notices, mode changes during reconnect and anchored scrolling. [HideModeConfig][hide] lacks the separate always-hidden notice list. |
| 4.7 | [Find units][find] exclude hidden entries, search visible bus labels and bodies and scan raw visible tool entries. | [Search tests][search] and [viewport][viewport] cover indexed search. Search only visible text, including tool labels. Compare newest-first wrap, 256-byte query and 100,000-hit caps, table cells, quote decoration and recount after toggle. |
| 4.8 | Connecting, dashboard failure and status, terminal problem and no-tabs lines center in the whole window. See `connectingUsesWhiteCursorPulse` and `aFailedLinkShowsOnTheDashboard`. | Check all five states through [shell][shell] at two sizes, including disconnected-card precedence. |
| 4.9 | Mobile policy widens replies and prompts. Touch drag scrolls and double tap quotes. See `mobileWidthFollowsLivePolicy`. | [Chrome](../../app/window/chrome.cpp#L518) computes mobile widths. Verify actual transcript, table edges and touch selection on phone and tablet. |
| 4.10 | Page and end jumps, selection, quote, Markdown copy, Find and hide all have keys. | [Shell][shell] routes Find and hide. Exercise the full key table including Linux and Windows modifiers against the focused transcript. |
| 4.11 | [Policy][policy] supplies words, geometry, colors, prefixes and notice filters. | Compare effective window defaults and live overrides against policy, including merge and close-all labels and the three stale-delivery fragments. |

## December 21 decisions

Keep v1’s single-symbol conversions, draw full-width rules and search only visible text.
Inspect both the records sent by the server and the Find index with hide mode on and off (4.6–4.7).

[engine]: ../../app/engine/engine.cpp#L2307
[viewport]: ../../app/window/transcript.cpp
[paint]: ../../app/window/widget_renderer.cpp#L321
[shell]: ../../app/window/window_shell.cpp
[hide]: ../../app/window/transcript.h#L260
[filter]: ../../app/sync/server_sync.cpp#L21
[search]: ../../app/window/tests/transcript_search_test.cpp
[view]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp
[markdown]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/chat_markdown.cpp
[policy]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/config.json
[tests]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp
[file]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/server/reply_image.cpp
[usage]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/server/conversation.star#L49
[muse]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/drivers/rpc/nexus_rpc/muse_account.py#L44
[find]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L4279
[usage-test]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/server/usage_card_test.cpp
[image-test]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/server/reply_image_functional.cpp
