# Chrome and sound parity

Source comparison of v1 `73f5e722b` and v2 `07f1db52c`. These are implementation findings and checks to run.
A passing callback test alone cannot establish audible output.

## [Chrome](../ui-spec/03-chrome.md)

V1 evidence includes [defaults][config], [window rules][rules], [layout and input][view],
[bundle exchange][bundle], [input cases][input] and [session commands][sessions].
V2 splits the work across [layout][layout], [shell][shell], [drawing][draw], [policy][workspace] and [engine][engine].

| Section | V1 behavior | V2 evidence and next check |
|---|---|---|
| 3.1 | Linked rules, local override, last good on error | [Theme][theme] and engine consume selected opacity and canvas settings. Exercise full server bundle deployment, refusal, local apply and reconnect. |
| 3.2 | One window adapts to form factor | Compare [responsive metrics][layout] and actual rendered frames for the same roster at each size. |
| 3.2.1 | Desktop overlay uses a 55 point header and centred columns | Layout computes 55. Check overflow and the panel touching the divider in the renderer. |
| 3.2.2 | Normal desktop opens centred at 1000 × 780 | [Mac entry][mac] uses `--no-overlay`. Match `--windowed`, title, initial frame and Escape behavior. |
| 3.2.3 | Tablet uses 20 point edges, 44.6 header and iPad terminal button | Layout inflates the strip to at least 50 before rules for touch. Separate hit area from visual height and exercise the button. |
| 3.2.4 | Phone starts at a list and enters one conversation | Layout hides the strip. Test complete list, title, back and keyboard transitions on device. |
| 3.2.5 | Empty, narrow and long-title cases retain navigation | Layout puts the clock after overflowing tabs. Add a bounded scroll lane and reveal selection after resize. |
| 3.3 | Hidden overlay toggles globally and returns focus | [Controller][overlay] handles hide and focus. Compare hotkey, blur and focus restoration across desktop hosts. |
| 3.4 | System window has normal resize and close behavior | Check the Mac ordinary launch path and corresponding Windows and Linux host behavior separately. |
| 3.5 | Safe areas, tablet edges and phone spacing | Layout has insets and form factors. Drive all eight independent phone settings through rotation. |
| 3.6 | Dark palette with explicit slot alpha applied last | Engine reads canvas overrides. Check background, overlay opacity, palette precedence and unset on rendered pixels. |
| 3.7 | Stable grouped tabs | [Tab model][model] and renderer draw native tabs. Compare order and selected identity on roster updates. |
| 3.7.1 | Reserve the wider face and keep the clock clear | Layout estimates widths. Measure both faces and test drag targets across clipped groups. |
| 3.7.2 | Selected pill, muted peers and activity indicators | Renderer uses selected fill and work and unread counts. Compare hover, stopped, disconnected and drag states. |
| 3.7.3 | One step per press with wrap, dirty close asks, last clears, local shell undo | Policy declares navigation and renderer handles undo. Verify menu-open wrap, dirty and clean cases, same shell for 600 seconds and 16-entry cap. |
| 3.7.4 | Split around a Mac notch or move below a narrow one | Layout uses edge insets. Supply housing bounds and test either side of the 280 × k lane threshold. |
| 3.7.5 | AI names persist across session changes and only the person creates sessions | Renderer paints supplied titles. Check dashboard aliases, named `/new` and Command-N against one persistent AI tab. |
| 3.8 | Desktop local clock updates each second | Policy reads `clock_text`. No producer found in engine or native strip. Wire time formatting and check minute rollover while visible. |
| 3.9 | Rounded pills, strip and panel corners | Renderer fills a rectangular strip. Compare canvas pixels at strip and overflowing panel corners. |
| 3.10 | Shared persisted zoom from 0.5 to 2 in 0.1 steps | Policy declares commands and layout uses scale. Verify application to all tabs, clamp and reopen. |
| 3.11 | Font faces, weights and role-specific metrics | Trace native text runs to rendered glyphs. Compare selected and normal titles, code and fallback characters. |
| 3.12 | Body 28, pitch 39.76, footer 28 | Model defaults footer to 12. Align effective metrics and test independent changes to spacing. |
| 3.13 | Exact glyphs, truncation, icons and image fallback | Check renderer and transcript against quote, list, overflow, ellipsis and image examples. V1 [parser][parser] recognizes absolute image paragraphs outside tables. |

## [Sound](../ui-spec/09-sound.md)

V1 evidence includes [decoder][decoder], [synth][synth], [output tests][output], [quiet settings][quiet]
and [notifications][notify]. Compare v2 [cue types][types], [player][player], [shell events][shell]
and [callback test][test].

| Section | V1 behavior | V2 evidence and next check |
|---|---|---|
| 9.0 | Local feedback once per action, silence on AI replies | Shell requests several cues. Capture the event sequence and check server echoes stay silent. |
| 9.1 | Live sound overrides, named aliases and rollback | Player sets slots in memory. Connect policy decoding and test a refused update preserving prior sounds. |
| 9.2 | Up to four parts with gaps and named single parts | CueSpec describes one part. Add ordered parts, shape fields and invalid-reference fixtures. |
| 9.3 | Shaped attacks, sweeps and repeatable noise | Compare synthesized PCM sample by sample with v1 at multiple output rates. |
| 9.4 | Tab aliases select at 710 to 510 Hz for 42 ms, hold silent | Twelve presets include distinct Tab and Select tones. Import the complete slot set and verify aliases and silent gains. |
| 9.5 | Image copy selects, text copy flicks, menu steps follow movement | Shell uses Open for an archive question. Map dedicated slots and test send, hold, close, archive, cancellation and menu repeat. |
| 9.6 | Fade old sound over 5 ms and duck overlapping cues by 0.7 down to 0.35 | Player ramps new samples and applies 0.65 within 60 ms. Port overlap mixing and stalled-output recovery. |
| 9.7 | Platform playback without microphone access | Only tests attach a sink in app. Connect live outputs and exercise interruption and resume on each host. |
| 9.8 | Conversation quiet survives restart and respects lock and handover | Player has a mute bit and lock check. Policy marks `/quiet` unavailable. Implement conversation choices and test switching, restart and mute during playback. |
| 9.9 | OS notification sound follows its own settings | No `notification_sound` consumer found in app or scripts. Check active, background and quiet conversations independently of cue mute. |

[layout]: ../../app/window/chrome.cpp
[model]: ../../app/window/chrome.h
[shell]: ../../app/window/window_shell.cpp
[draw]: ../../app/window/widget_renderer.cpp
[workspace]: ../../scripts/views/workspace.star
[theme]: ../../scripts/views/theme.star
[engine]: ../../app/engine/engine.cpp
[mac]: ../../app/engine/macos_client_main.mm
[overlay]: ../../app/application/overlay_controller.cpp
[types]: ../../app/window/terminal_audio.h
[player]: ../../app/window/terminal_audio.cpp
[test]: ../../app/window/tests/window_tests.cpp
[config]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/config.json
[rules]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/client/window.star
[view]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp
[bundle]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/sync/ui_bundle.h
[input]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp
[sessions]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_session_menu.cpp
[parser]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/chat_markdown.cpp
[decoder]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/window_app.cpp
[synth]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/ui_audio_cue.cpp
[output]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_ui_audio_output.cpp
[quiet]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/sound_choices.cpp
[notify]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/desktop_notify.cpp
