# UI parity

`v1_parity_ui` compares the MCP listing, receipts, layer and history with the v1 fixture. It also tests refusal of an undo that would restore a locked dashboard setting. A difference still fails the strict test.

`app_ui_tool_test` with Starlark enabled checks the v2 contract separately. Seven differences from the v1 record are overrides.json beside the fixture (T01, C03, C13, C16, C20, C21, D02). This test applies each patch and prints its name and reason. An unknown root names v1's client settings plus client_lock, rescue_chord, and theme_mode.

| v1 case | What v2 requires |
| --- | --- |
| T01 | The tool says to use unset or undo. The layer lives in the store, so deleting ui-layer.json is the wrong instruction. |
| C03 | A field the shipped theme leaves unset notes that the rules give its default, and those rules are `scripts/views/theme.star`. |
| C20 | An unknown field uses that same theme.star note. origin/main still says `client/window.star`. |
| C13, C21 | An unknown root lists v1's 60 client settings plus `client_lock`, `rescue_chord`, and `theme_mode`. |
| C16 | Set of `ui_keys` is refused because the frame does not apply that root yet, before the locked-parent sentence. |
| D02 | `show` includes `theme_mode`, `tab_style`, and `transcript_style`, and lists the eleven v2 locks after the fifteen shared ones. |

Any other difference needs investigation. The unit tests also check that the broker and Starlark agree on the ordering and reasons for the locks and that a missing lock decision cannot authorize a change.
In the v2-parity job the test is labelled `v1-parity-not-run`. Its binary stays out of `v1_parity_tests` because a cold `nexus_app_starlark` build does not finish inside 2 minutes. It runs in a job without that build inside the 2 minutes, or in this job once the build is kept warm. Before it was left out it ran, 54 of 60.
