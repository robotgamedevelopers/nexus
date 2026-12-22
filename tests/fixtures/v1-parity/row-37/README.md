# v1 parity, PORTS row 37: an automatic model fallback shows in the switch bubble

Row 37 of PORTS.md: v1.0.72, PR #1837 (main commit 8c9c8ef27, "Show an automatic model fallback in the blue switch
bubble"). v2 home: `app/sync/session_cursor.cpp`, `app/window/transcript.cpp`. Done check: a sync test with a fallback
event renders "Switched to Opus. Out of Fable credits" in the switch bubble style.

The answers are release v1.0.80's (`6f6b54693`). All sources are `git show 01058c7a:<path>`, where the cited code is
the same. All data is synthetic (invented AI names `ada`, `quill`; the address
`subscriber@example.test` is v1's own test address). Nothing here touches credentials, accounts' secrets or the roster:
"credits" is the model quota, and the case data has no account at all.

## What v1 does

1. The server (`src/sync/hub.cpp:5537-5568`, `Hub::switchModelAfterLimit`): when a Claude session is held at a model
   limit (`modelLimitPending`) and policy says switch, the session moves to `model_after_limit` on the same account at the
   same effort and commits one Notice whose text is `"Switched to " + Model + ". Out of " + Was + " credits"`, with
   `accountEmailEnd = kAccountSwitchPrefix.size()` (12): the full-line switch marker. `Model`/`Was` are the aliases with
   a capital first letter, no effort (`modelWords(model, {})`, hub.cpp:342-346); an empty current model reads "Fable"
   (`limitedModelWords`, hub.cpp:349-351). The notification is `"<Ai> switched to <Model>. Out of <Was> credits"`, the AI
   name capitalised. No switch (empty words) when not held, not Claude, no model offered, or the offer equals the current
   model (hub.cpp:5538-5545).
2. The window (`src/model.h:54-59`, `switchLine`): a Notice whose marker is >= 12, <= the text's size, and whose text
   starts with "Switched to " is a switch; its bubble line is the text up to the marker, or the whole text when the
   marker is exactly 12 (so the fallback shows the reason too). Anything else is an ordinary notice.
3. Shown always (`src/view.cpp:4248-4251`, `hiddenEntry`): a switch is never hidden, whatever the hide-mode profile's
   notice fragments say. Drawn as `Part::SwitchBubble` (`src/view.cpp:5360-5366`).
4. Look (`tests/window/test_input.cpp:1782-1792`; `docs/ui-configuration.md` `switch_fill`/`switch_outline`/
   `switch_ink`): fill `#1479b0`, outline `#5cb4ef`, bold (>= 600) white ink.
5. Before #1837 the words were "Switched to Opus (medium): out of Fable credits", unmarked, an ordinary notice
   (the `-` lines of the PR's hub.cpp, sync_test.cpp, drivers_functional.cpp hunks).

## Files and cases (22 fixture rows; the test adds Y1)

- `server-cases.tsv` (8): S1 the PR's own case (`tests/sync/sync_test.cpp:1705-1738`, `hub_model_limit_auto_switch`:
  ada, fable, medium, opus); S2 empty model reads Fable; S3 effort kept but not in the words; S4 another pair, same
  formula; S5 not Claude, S6 not held, S7 offer equals current, S8 no offer: no switch.
- `window-cases.tsv` (10): W1 the fallback line as a switch bubble, whole line (`test_input.cpp:1766-1781`); W2 the same
  in hide mode under a profile hiding "Switched to " (`view.cpp:4251`; test comment "Plant: the profile's "Switched to "
  fragment back"); W3 an account switch keeps only up to the email; W4 a label-only switch; W5 the pre-#1837 unmarked
  words stay an ordinary notice; W6 marker below 12, W7 marker beyond the text, W8 text not starting "Switched to ", W10
  an AI entry: no bubble (`model.h:56-57`); W9 an ordinary notice the profile hides stays hidden (control).
- `style.tsv` (3 colours, 1 weight): the switch bubble look.
- The test adds Y1: the marker survives v2's synced transcript encode/decode (`SyncedTranscriptEntry`).

## Expected status on v2 (2542e007f)

FAIL. Missing in v2: the server switch (S1-S4), the switch marker on `window::TranscriptEntry` and
`sync::SyncedTranscriptEntry` (W1-W4, Y1), any producer of `TranscriptBlockKind::SwitchBubble` (declared in
transcript.h, never made), the hide-mode switch exception, and the theme's `switchOutline` / `switchInk`
(`scripts/views/theme.star` has only `switchFill`). Passing today as controls: S5-S8, W5-W10, the fill colour.
The test: `tests/behaviour/v1-parity/row-37/`.
