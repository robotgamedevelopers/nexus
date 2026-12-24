# UI parity

`v1_parity_ui` compares the MCP listing, receipts, layer and history with the v1 fixture. It also tests refusal of an undo that would restore a locked dashboard setting. A difference still fails the strict test.

`app_ui_tool_test` with Starlark enabled checks the v2 contract separately. Six differences from the v1 record are overrides.json beside the fixture (T01, C03, C13, C20, C21, D02). v1_parity_ui applies each patch and prints its name and reason. An unknown root names v1's client settings plus client_lock, rescue_chord, and theme_mode.

| v1 case | What v2 requires |
| --- | --- |
| T01 | The tool says to use unset or undo. The layer lives in the store, so deleting ui-layer.json is the wrong instruction. |
| C03 | A field the shipped theme leaves unset notes that the rules give its default, and those rules are `scripts/views/theme.star`. |
| C20 | An unknown field uses that same theme.star note. origin/main still says `client/window.star`. |
| C13, C21 | An unknown root lists v1's 60 client settings plus `client_lock`, `rescue_chord`, and `theme_mode`. |
| D02 | `show` lists the eleven v2 locks after the fifteen shared ones. The override does not change theme_mode, tab_style, or transcript_style. |

Any other difference needs investigation. The unit tests also check that the broker and Starlark agree on the ordering and reasons for the locks and that a missing lock decision cannot authorize a change.
In the v2-parity gate the test is `v1_parity_ui`. The six overrides above are why the earlier run was 54 of 60. The gate builds `v1_parity_ui_test` and the test must pass.

One difference is not an override, since every step from C07 on stands on it: v2 refuses to set `overlay_opacity` until its window draws it (row 4.8). The rig answers that one question as v1 does; `app_ui_tool_test` (`test_not_yet`) holds v2 to the refusal.
