# Activity, motion and scrolling

Source review of v1 `73f5e722b` and v2 `07f1db52c`. Checks below are work to run. A model or widget test alone does not establish desktop behavior.

## [Activity bar](../ui-spec/06-knight-rider-bar.md)

V1 references include the [view](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/view.cpp), [glow tests](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/window/scanner_glow_test.cpp), [input tests](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/window/test_input.cpp#L591) and [server activity](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/sync/hub.cpp#L5701).

| Section | V1 behavior or stated target | V2 evidence and next check |
|---|---|---|
| 6.1 | A light for every active agent, immediate feedback on send | [Shell](../../app/window/window_shell.cpp#L925) updates per-session bars. Connect them to the [AI workspace](../../scripts/views/workspace.star) and verify the first frame before acknowledgment. |
| 6.2 | Sit beside a short person bubble, wrap after half width, put Down below the text | [Renderer](../../app/window/widget_renderer.cpp#L599) places lamps at a widget origin. Lay out against the transcript tail and check both sides of the wrap threshold. |
| 6.3 | Blue during work, grey after Stop settles, red for broken, hollow for link loss | [Activity rules](../../app/sync/session_cursor.cpp#L247) distinguish passive waits. Exercise real mail, jobs, reconnect, new session and optimistic send. See credit decisions below. |
| 6.4 | Per-session 1.5 s sweep, 0.25 s count hold, 0.35 s tail, single lamp pulse in counterphase to caret | [Bar](../../app/window/transcript.cpp#L2213) and [paint](../../app/window/widget_renderer.cpp#L623) differ. Paint advances by step modulo count. Feed actual lamp levels and test tab switches with a clock. |
| 6.5 | Rounded lit core, halo and bloom across display headroom | [Rasterizer](../../app/engine/engine.cpp#L1096) fills rectangles. Port glow and compare SDR and HDR frames. |
| 6.6 | Spread, pause 0.1 s, fold and fade, handle concurrent changes | Drive all 14 transitions through the bar and frame renderer, including going offscreen during spread. |
| 6.7 | Each press flashes once, quadratic 300 ms fade then 55 ms dark | [Nudge](../../app/window/transcript.cpp#L2249) uses 250 ms linear fade. Match timing, stopped feedback and repeat suppression. |
| 6.8 | Empty nudge gives feedback only. Pending prompts are taken once mid-turn. | [Unit checks](../../app/window/tests/window_tests.cpp#L879) test a boolean. Wire the Enter path and count server takes with and without queued prompts. |
| 6.9 | Reduced motion freezes the sweep at quarter cycle and suppresses flash | Feed [animation policy](../../app/window/transcript.cpp#L858) into painting and check static frames during a nudge. |
| 6.10 | Two-thirds cap and grey +N pill | [Layout tests](../../app/window/tests/window_tests.cpp#L2098) cover clipping. Verify narrow desktop and phone frames with four-digit counts. |
| 6.11 | Steady menu lights use scanner blue while trying and red for Down | [Menu model](../../app/window/window_shell.cpp#L1157) and [paint](../../app/window/widget_renderer.cpp#L889) support an outline. Resolve exceptions below and test shown and background sessions. |
| 6.12 | Display only. Enter variants, Stop, new session and session switching affect it. /agents reports a count. | [Workspace](../../scripts/views/workspace.star#L38) marks /agents unavailable. Implement count reply and test all chords without focus theft. |

### Decisions still open

- [V1 sync assertions](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/sync/sync_test.cpp#L2760) require grey under the exhausted-credit bubble. R257 hides the light. [Roadmap](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/docs/roadmap.sexp#L1252) records a later request for red on both surfaces. V2 maps idle to None in sync and red in the menu. Keep trying blue.
- V1 shows a running file job as Working even when credits run out. V2 outside Stop gates external waits on credits. Resolve running jobs separately from uncollected results.
- [V1 menu](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/view.cpp#L8055) uses a solid grey Lost dot. R035 calls for a hollow ring.

V1 [scannerFit](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/scanner_glow.h#L252)
preserves the reported count when measuring overflow. The v2 sync cursor caps child counts at 4096.
Keep the 1024-label limit distinct from the number of active agents.

## [Motion and scroll](../ui-spec/08-indicators-motion-scroll.md)

Compare the v1 view above with [overlay timing](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/toggle_motion.h), [glide checks](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/window/test_scroll_glide.cpp), [list checks](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/voice/test_finger_scroll.cpp#L35), [Android checks](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/tests/android/touch_pan_unit.cpp#L81) and [link tracking](https://github.com/robotgamedevelopers/nexus/blob/73f5e722b/src/chat_selection.cpp#L259).

| Section | V1 behavior or target | V2 evidence and next check |
|---|---|---|
| 8.1 | Respect idle, power, reduced motion and headroom | [Animation policy](../../app/window/transcript.cpp#L858) is partial. Check OS settings through rendered output and idle frame scheduling. |
| 8.2 | Connecting line at AI foot or empty Dashboard center | Add to the workspace during Connecting. Check wrapping, static full brightness and removal on connection. |
| 8.3 | Optional streaming glyph glow, off by default | Extend [transcript painting](../../app/window/widget_renderer.cpp) with timed grapheme runs. Check HDR and the 16-run bound. |
| 8.4 | Optional send flash, off by default | Match by session, generation and text. Test plain, held and queued sends. Held slash and reduced-motion guards are spec targets. |
| 8.5 | Mac hotkey alone animates, reversible 120 ms fade and zoom after fresh frame | [Apple window](../../core/window/apple.mm#L531) orders out. Verify veil, reversal, click-through and keyboard return before declaring parity. |
| 8.6 | Foreground transition activity for at least 350 ms | Check Mac activity lifetime across rapid toggles and early cancellation. |
| 8.7 | Separate notch, pixel, key and touch input | [Engine scroll](../../app/engine/engine.cpp#L3976) forwards a vertical delta to transcript. Route per surface and input type. |
| 8.8 | Follow tail, preserve position per session and through hide, page by 90 percent | [Shell](../../app/window/window_shell.cpp#L1285) clamps offsets and [transcript](../../app/window/transcript.cpp#L2010) anchors hide changes. Test held send, incoming text and tab round trips. |
| 8.9 | Instant reveal, Find near one third down | [Transcript](../../app/window/transcript.cpp) has Find positioning. Check long selections, account rows and tabs after resize. |
| 8.10 | Help scrolls by line or page with one line overlap | Route wheel and keys inside the card. Test clamping, reopen at top and Escape alone closes. |
| 8.11 | Dashboard coast, spring, rubber band and held-key glide | [Theme](../../scripts/views/theme.star#L155) names ui_scroll. Connect live values to page movement and replay glide checks. |
| 8.12 | Phone list follows drag, catches fling, springs at ends | Port list physics with tunable thresholds. Check row cancellation and changing list size. Keyboard reveal remains a target. |
| 8.13 | Android cancels the pointer at slop and coasts on release | Route synthesized pan outside the phone list. Replay tuning and coast interruption cases. |
| 8.14 | Keyboard dismissal excludes gestures and tabs. Link slop is independent. | Exercise default 10 px touch and 3 px link thresholds plus changed settings through the input path. |
| 8.15 | Tab and dialog selection pulses and flashes | Implement headroom-aware fill in the renderer. Compare timed SDR and HDR frames and zero energy. |
