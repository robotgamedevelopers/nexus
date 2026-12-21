# v1 parity behaviour test: PORTS row 42 (#1894, per-dashboard profiles)

`row42_dashboard_profiles_test --root <repo>` reads `tests/fixtures/v1-parity/row-42/` (v1's behaviour, cited there)
and drives v2: the Starlark views through `ViewsHost` (`scripts/views/host/views_host.h`), the `nexus_ui` layer op
(`ViewsHost::apply_ui_layer_op`, `scripts/views/theme.star`), and `app/migration`'s `parse_v1_server_config`. Each case
prints PASS or FAIL with what v2 answered; exit 1 if any failed.

The Starlark entry points the port must provide are listed once, in the `Entry` constants at the top of the test
(`parse_dashboard_lines`, `dashboard_tabs`, `dashboard_look`, `shipped_dashboard_profiles`, `board_address`,
`read_dashboard_profiles`, `dashboard_page_style`, `dashboard_look_applies`, all in `scripts/views/workspace.star`). If
the port puts them elsewhere or names them otherwise, change those constants only.

Expected on v2 at `2542e007f`: fails. None of the entry points exists; `theme.star` refuses `dashboards` as
`unknown root key: dashboards` rather than as locked to the client profile; `V1Dashboard` has no `id` and
`parse_v1_server_config` reads `dashboard id=sprint https://board.test/ Work queue` as address `id=sprint`, name
`https://board.test/ Work queue`. So every case fails today (68 of 68; the url-first migration case parses right but has no `id` to carry).

Not wired into the root build: `CMakeLists.txt` here says the one line to add.
