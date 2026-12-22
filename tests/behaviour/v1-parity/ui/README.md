# UI parity

`v1_parity_ui` compares the MCP listing, receipts, layer and history with the original v1 fixture. It also tests refusal of an undo that would restore a locked dashboard setting. A difference still fails the strict test.

`app_ui_tool_test` with Starlark enabled checks the v2 contract separately. Six v1 cases deliberately differ.

| v1 case | What v2 requires |
| --- | --- |
| T01 | The tool describes `unset` and `undo`. The store owns the layer, so deleting a v1 file would give the wrong instructions. |
| C03, C20 | A missing setting points to the active validator in `scripts/views/theme.star`. |
| C13, C21 | An unknown root lists the 24 roots recognized by the current window. The 60 v1 roots include settings the v2 validator does not support. |
| D02 | `show` includes all 15 shared locks and 11 additional rules for rescue shortcuts, client locking, focus, banners and scanner geometry. All 26 must refuse changes. |

Any other difference needs investigation. The unit tests also check that the broker and Starlark agree on the ordering and reasons for the locks and that a missing lock decision cannot authorize a change.
In the v2-parity job the test is labelled `v1-parity-not-run`. Its binary stays out of `v1_parity_tests` because a cold `nexus_app_starlark` build does not finish inside 2 minutes. It runs in a job without that build inside the 2 minutes, or in this job once the build is kept warm. Before it was left out it ran, 54 of 60.
