# v1 parity fixture, PORTS row 38: session menu dots in the cursor colours

v1 1.0.67, PR #1322 (merge 2ba6b763d; commits 1e0b77f82, b44459705). Source read on main `01058c7a`; the
answers are the same at release v1.0.80 (`6f6b54693`).
Glenn, 2026-12-10: "the circle should correspond to the cursor color for the AI, blue, red or grey".
All names, ids and labels are invented; nothing here is live data.

## The rule (v1)

Each row of the AI tab's session menu has a round light (dot). Its colour is the colour that session's state cursor is
drawn in:

| session state (cursor) | cursor look | dot colour | default (dark) |
|---|---|---|---|
| Working (in its tools) | Pulse | scanner blue: `transcript_style.scanner_ink`, else `tab_style.selected_fill` | `#86c5ff` |
| Busy (turn open) | Pulse | the same blue | `#86c5ff` |
| Down | Red | the cursor's red at breath level 0: `cursor_down_*` OKLCH in sRGB | `oklch(0.62 0.21 27)` = `#ea3d38` |
| Idle (stopped) | Grey | `tab_style.ink` | `#999999` |
| Lost (link lost, or no state held for it) | Outline | `tab_style.ink` | `#999999` |

Never `cursor_working`'s orange (no cursor draws it): the bug #1322 fixed coloured a row in tools by `cursorFill(Working)`.
Out of credits changes nothing (`withCredits` is the identity since 2026-12-10).

## Where each fact comes from (main 01058c7a, the same at v1.0.80)

- Dot colour: `src/view.cpp:8044-8047` (`cursorLook(row.state)`: Pulse -> `scannerInk.value_or(tabs.selectedFill)`,
  Red -> `cursorFill(look, state, 0)`, else `tabs.ink`).
- Look per state: `src/cursor.cpp:5-16` (`Busy`, `Working` -> Pulse; `Idle` -> Grey; `Down` -> Red; `Lost` -> Outline),
  `src/cursor.h:11-29`.
- Row state: `src/frame_host.cpp:1856-1872` (`sessionList`: shown row = the tab's cursor now, others
  `withCredits(cursorFrom(phase, heardMsAgo, &row.activity), credits)`); `src/view.h:328-333` (`SessionMenuRow`,
  "the row's light: grey stopped, blue at work, red down"; rows newest first, `src/view.cpp:7976`).
- Activity -> cursor, lost link, no state -> Lost: `src/sync/client.cpp:50-67` (`cursorFrom`), `linkLost` `:32-34`;
  credits identity `:40-44` (`withCredits`), contract `src/sync/client.h:47-57`.
- Red: `src/view.cpp:757-782` (`cursorFill`, `Down` -> `cursor_down_lightness/chroma/hue`);
  `policy/rules/config.json:544-546` (0.62, 0.21, 27).
- Grey and blue defaults: `policy/rules/config.json:294` (`tab_style.ink` `#999999`), `:297`
  (`tab_style.selected_fill` `#86c5ff`); `docs/policy.md:1457` (scanner uses the tab selection colour unless
  `transcript_style.scanner_ink`).
- v1 test: `tests/window/test_session_menu.cpp:611-640` `eachLightIsItsCursorsColour` (tools/busy blue, down red by
  `r > g + 0.2 && r > b + 0.2`, stopped grey, tolerance 0.01 per channel; rows `stopped, down, busy, tools`).

## Cases (`cases.json`, 5 cases, 14 rows)

1. `v1_test_each_light_is_its_cursors_colour`: v1's own test: working, busy, down, idle -> blue, blue, red, grey.
2. `link_lost_every_dot_grey`: link lost: every row Lost -> grey, even a working or down one.
3. `no_activity_held_is_lost_grey`: a row with no activity held -> Lost -> grey.
4. `out_of_credits_changes_nothing`: credits out: idle grey, busy/working blue, down red.
5. `scanner_ink_overrides_blue`: `transcript_style.scanner_ink` set -> the blue dot takes it.

`activity` is the server's session activity (`sync/sessions.h:155`: idle, busy, down, working; `null` = none held).
`link` is `connected` or `lost` (`linkLost`). Colours compare per sRGB channel within `tolerance`; red also by `red_rule`.
`expect_order` is v1's newest-first row order (ids grow with age reversed), informational for this row.
