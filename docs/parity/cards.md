# Cards, menus and bars

[Cards][a] and [menus][b] against v1 `73f5e722b` and v2 `07f1db52c`. Source and test inspection only.
The v2 column describes the reviewed window paths. A parser, layout flag or controller alone leaves the interaction open.

| Section | v1 behavior and evidence | v2 evidence | Next repair or check |
|---|---|---|---|
| 7.1 Placement | [View][view] centres cards or places mobile dialogs high. [Popup tests][pop] guard the two forms. | [Renderer][render] has generic modals and separate overlays. | Share placement across lists and questions. Check small windows and software keyboards. |
| 7.2 Look | [View][view] clips the dim below the strip and rings active cards. | [Renderer][render] draws individual overlays. | Compare pixels at strip, corners and ring under reduced motion. |
| 7.3 Escape | [Popup tests][pop] cover prompt suppression and dismissal. | [Shell][shell] suppresses the prompt and [renderer][render] restores focus. | Exercise nested Escape, outside press, blocked typing and strip exceptions. |
| 7.4 Values | [Defaults][defaults] supply sizes, fills and timing. | [Theme][theme] and [renderer][render] split style and drawing. | Override each value in the chapter and compare painted bounds and colours. |
| 7.5 Disconnected | [View][view] delays the card by one second after loss and exempts terminals. | [Shell][shell] tracks link age for session status. No equivalent card found there. | Simulate silence for six then seven seconds, recovery and wire refusal. Check Stop still works. |
| 7.6 Lock | [View][view] hides the workspace and keeps terminals alive. | [Lock controller][lock] and [desktop fixture][locktest] cover relocking. | Verify launch, background, inactivity and unlock on device with no names visible. |
| 7.7 Ask | [View][view] masks paste. [Frame host][host] separates sign-in codes from vault writes. | [Controller][ask] and [desktop fixture][asktest] cover secret entry. | Check code retry, save failure, prompt focus and caller receipt without secret bytes. |
| 7.8 Vault | [Popup tests][pop] cover wrapped names and hold to reveal. [Frame host][host] trims only API key padding on writes. | [Ask][ask] covers entry. [Policy][policy] marks `/secrets` unavailable. | Wire list, read, write and refusal. Test quoted values, preserved spaces and release to mask. |
| 7.9 Server | [Policy][v1policy] supplies a body title and address field. [Popup tests][pop] check keys. | [Shell][shell] has a dialog menu state. | Implement mobile address entry, invalid input, no-server reopen and deferred server change. |
| 7.10 Questions | [Policy][v1policy] declares seven cards. [Last-session test][last] distinguishes clear from archive. | [Shell][archive] builds an archive question. [Policy][policy] marks logout unavailable. | Keep the last tab and draft, confirm dirty clears, target the lit row and wire logout. |
| 7.11 Account picker | [Input][input] requires an explicit choice and sign-in as needed. | [Policy][policy] marks `/account` unavailable and gives hints for aliases. | Open the picker for signed-out and explicit selection. Verify native focus and the selected account stay put during preview. Test confirmation and cancellation. |
| 7.12 Accounts | [View][view] marks the current account and truncates inside the card. | [Shell][shell] has menu suppression. | Render actual accounts and sign-in row. Test long labels, current selection and missing roster. |
| 7.13 Limit | [Input][limit] exercises a pending offer with account before model. | No corresponding choice handler found in [shell][shell]. | Bind choices to the session and request. Test a single option, dismissal, reconnect and one submission. |
| 7.14 Help | [Input][help] builds a sheet from live commands. [Help input][helpkeys] consumes typing. | [Policy][policy] reports help unavailable. | Build a scrollable sheet and verify Escape and the touch close pill. Typing `/help` again leaves the sheet open and the draft untouched. |
| 7.15 Menus | [View][view] joins the menu to its tab and suppresses the prompt. | [Renderer][render] paints session rows over a rounded rectangle. | Match seam, row hover, mark, clipping and caret restoration. |
| 7.16 Sessions | [Menu tests][menu] cover following and [view][follow] resets the home tab on keyboard steps. | [Shell][shell] handles pointer selection and [policy][policy] routes session keys. | Check tab wrap, cursor colours, command release and first-frame content. Escape restores the initial tab and session across multiple steps. |
| 7.17 Load | [View][view] opens archived sessions with Command-L or `/load`. | [Policy][policy] defines a loader and Command-L but marks `/load` unavailable. | Converge both entry points. Check row ten, refusal recovery and no load on cancel. |
| 7.18 Touch accounts | [View][view] anchors the popup to the title or tab. | [Shell][shell] tracks the menu kind. | Connect tap, release, outside dismissal and account actions without focus theft. |
| 7.19 Model and effort | [Frame tests][frames] cover picker interaction. | [Policy][policy] parses both commands. | Exercise selection through the window and restore the original draft after choice or cancel. |
| 7.20 Phone | [Phone layout][phone] scales list and back bar with text zoom. | [Chrome][chrome] computes visibility and minimum heights. | Bind the eight values, reserve symmetric title space and distinguish taps from drags. |
| 7.21 Find | [View][view] wraps steps and counts long history progressively. | [Window tests][tests] exercise input, navigation and highlights. | Check visible-only matches, loading counts, the 100000 cap, tab switch and focus return. |
| 7.22 Terminal keys | [View][terminal] retains reopenable shells on close. | [Chrome][chrome] supports tab undo. | Route iOS caps and latched Control. Prove same-shell undo, expiry and eviction. |
| 7.23 Tray | [Command rules][files] keep staged files for prompts and let queries pass uploads. | No equivalent tray found in [shell][shell]. | Add stamps, overflow, failures and removal. Check upload order, held text, goal and unknown slash prompts. |
| 7.24 Voice | [Voice window][voice] manages recording and routing. | [Chrome][chrome] reserves bar space and [shell][shell] tracks phase. | Wire microphones, permission refusal, transcript routing, reply display and Watch relock. |

Glenn confirmed the modal Help behavior and Escape as undo on December 21.
Check that arrow keys in the account picker move only the highlight. Keep native focus and account selection
fixed until Enter confirms a choice.

[a]: ../ui-spec/07-cards-menus-bars-a.md
[b]: ../ui-spec/07-cards-menus-bars-b.md
[render]: ../../app/window/widget_renderer.cpp
[shell]: ../../app/window/window_shell.cpp
[archive]: ../../app/window/window_shell.cpp#L698
[chrome]: ../../app/window/chrome.cpp
[lock]: ../../app/window/client_lock.cpp
[locktest]: ../../app/tests/engine_desktop_client_lock_test.cpp
[ask]: ../../app/window/secret_dialog.cpp
[asktest]: ../../app/tests/engine_desktop_secret_dialog_test.cpp
[theme]: ../../scripts/views/theme.star
[policy]: ../../scripts/views/workspace.star
[tests]: ../../app/window/tests/window_tests.cpp
[view]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp
[pop]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_popups.cpp#L1407
[defaults]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/config.json
[host]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/frame_host.cpp#L1072
[v1policy]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/policy/rules/client/window.star#L339
[last]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_session_menu.cpp#L2100
[input]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp#L10801
[limit]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp#L10958
[help]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_input.cpp#L13504
[helpkeys]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L11366
[menu]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_session_menu.cpp
[follow]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L10734
[frames]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/tests/window/test_frames.cpp
[phone]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/phone_layout.h
[terminal]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/view.cpp#L9190
[files]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/docs/policy.md
[voice]: https://github.com/robotgamedevelopers/nexus/blob/73f5e722be593105b259122f5c041f9faf5f77de/src/voice_window.cpp
