# Per-dashboard profiles (PORTS row 42, #1894)

`row42_dashboard_profiles_test` checks v2 against the v1 cases in `tests/fixtures/v1-parity/row-42/`.
It checks that a stable dashboard ID preserves the selected profile across tab renames, that
`parse_v1_server_config` carries the ID through migration, and that `theme.star` restricts dashboard
configuration to the client profile.

## Starlark entry points

The test contract covers eight functions in `scripts/views/dashboard_*.star` through `ViewsHost`.

- `parse_dashboard_lines`, `dashboard_tabs` and `board_address` parse dashboard definitions, select tabs
  in order and identify the first displayable board.
- `shipped_dashboard_profiles`, `read_dashboard_profiles` and `dashboard_look` supply defaults, parse
  profile JSON and look up a dashboard's settings by profile ID.
- `dashboard_look_applies` checks whether those settings apply to the document URL.
  `dashboard_page_style` produces the stylesheet using the panel dimensions.

## Run row 42

From the repository root, enable parity tests in a unified v2 build. CMake registers row 42 when
both `nexus_game_views` and `nexus_app_migration` are available.

```sh
cmake -S . -B build -DNEXUS_V1_PARITY_TESTS=ON
cmake --build build --target row42_dashboard_profiles_test
ctest --test-dir build -R '^v1_parity_row42_dashboard_profiles$' --no-tests=error --output-on-failure
```

To see every case, run `row42_dashboard_profiles_test --root <repo>` directly.
It prints PASS or FAIL for each case and exits with status 1 if any fail.

## Historical baseline

At `2542e007f`, all 68 cases were expected to fail. The view functions were absent, the theme
treated `dashboards` as an unknown key, and migration parsed `id=sprint` as the address.
Even URL-first entries lacked a field to carry the dashboard ID.
