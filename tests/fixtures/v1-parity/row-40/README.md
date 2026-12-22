# v1 parity fixture: PORTS row 40 (header tabs beside the clock)

PORTS row 40: v1 1.0.72, PR #1911 (main commit e91b17750, read at main 01058c7a; the same at v1.0.80, `6f6b54693`). Behaviour: narrow header tabs stay
beside the clock, and the selected tab is revealed after resizing. v2 home: `app/window/chrome.cpp`
(`TabStrip::compute_layout`). Done check: narrowing the window keeps the selected tab fully visible and none under the
clock.

All data is synthetic: AIs are named f1..f18 (titles F1..F18, v1 `aisNamed`/`titled`), the clock reads
"Fri 27 Nov 10:45 AM", the account caption is "Work". No real names, ids or times.

Source lines below are `git show 01058c7a:<path>`; the cited code is the same at release v1.0.80 (`6f6b54693`).

## v1 behaviour (src/view.cpp)

- 2304-2325: whenever the header has tabs (or the iPad +), the tabs of every group share ONE horizontal scroll lane
  (`header-tabs`, overflow scroll, min width 0, flex fill). The row is always the full window width. A fixed first group
  or the + can never push a later group past the clock or widen the window.
- 2136-2157 (`strip`, `fill`): each group strip is fixed width; only the last group grows (never shrinks) so its empty
  tail is a drop target. The lane scrolls when the groups do not fit.
- 2203-2233: with `tabs.reserveWidth`, each tab's width is known before layout (title advance + padding/border).
  For the selected tab the width is the wider of its title and its account button (caption advance + button
  padding/border + chevron + column gap, 2216-2226). `HeaderSpan` accumulates the selected tab's [left, right] in lane
  coordinates (2230-2234); any extension caption before the selection makes the span unmeasured (2335-2338).
- 2363-2408: the desktop clock is end-aligned and clipped. Beside a strip (no notch lanes) the clock gets only the room
  the selected pill leaves: `room = max(0, lane - (measured ? span.right - span.left : 0))`, margin right
  `min(22.4, room)`, margin left `min(16, room - marginRight)`, width `min(clockAdvance, max(0, room - margins))`, and
  the lane shrinks by `margins + width`. A wide selected pill wins over the date. -> `clock-budget.tsv`.
- 2410-2436 (scroll set at 2421): reveal. On a change of selection, lane width, or the selected span's right edge, with a measured span the
  lane's scroll is set in the SAME frame to `min(span.left, max(previous, span.right - laneWidth))` (no second frame,
  no stale layout). Unmeasured: `prUiReveal` now and once more after the next layout, never on every frame (so the
  person's own scrolling is not fought). -> `reveal-offset.tsv`.
- policy/rules/config.json 526-527: `clock_margin_right` 22.4, `clock_margin_left` 16 (the defaults used above).
- 10153-10157: a font change clears the cached tab and account-caption widths.

## v1 tests (tests/window/test_input.cpp)

- 14559-14581 `resizeKeepingHeaderSelection`: select the last tab, frame at 740x780, then one frame at 360x780: the
  selection is unchanged, the selected tab lies inside the lane (+-1), the lane's right <= window width; with an
  account caption ("Work", wired at 16239-16243, line 16241) the account button lies inside the selected tab.
- 14584-14622 `narrowHeader`: 18 AIs; forms desktop (Dashboard + AI groups, clock on), pad (system shows the clock: no
  header clock), single (one AI group, clock off); widths 520 and 390; selections last, 8, first; ONE frame per
  change. Checks: clock present iff desktop; the clock label's left `end` <= width; selected tab in [-1, end+1];
  window right <= width+1; the lane's parent (the row) spans the full width; lane in [-1, end+1]; selected tab inside
  the lane; the lane has a positive horizontal scroll range (it really overflows and scrolls).
- 14552-14556 `clockBounds`, 14632ff: the notch header keeps its lanes (row 40 must not regress it).

## Files

- `layout-cases.tsv` (20 cases): the two v1 tests above as data. `form`: desktop | pad | single | desktop-overlay
  (v1 `Harness(aisNamed(18), true)`, one AI group, clock not checked). `groups`: dashboard+ai puts a Dashboard tab
  first (v1 `sprint`), so the last index is 18. `prior_width`: the width of the frame before (resize), `-` none.
  `expect_clock`: 1 shown, 0 absent, `-` unchecked. `same_frame`: 1 means the reveal must hold on the first frame at
  the new width. Expected for every case: the selected tab lies wholly inside the tab lane, the lane ends at or
  before the clock's left edge, the clock and everything in the header lie inside the window, the lane overflows
  (scrolls), and with an account caption the caption lies inside the selected tab.
- `clock-budget.tsv` (7 cases): exact outputs of the clock budget at 2397-2406 (pt, k = 1).
- `reveal-offset.tsv` (6 cases): exact outputs of the reveal offset at 2420.
