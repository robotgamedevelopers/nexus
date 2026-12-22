# v1 parity fixture: PORTS row 42 (v1.0.72, #1894)

Per-dashboard CSS, script and panel fitting, selected by an optional stable `Dashboard.id` across tab renames;
dashboard scripts locked to the client profile. v1 source: `main` at `01058c7a` (`git show 01058c7a:<path>`), the same at v1.0.80; the PR
is `f6615917e` ("Configure CSS, script and panel fitting per dashboard (#1894)"). All names, addresses and scripts are
invented (`*.test`, `*.example`).

Driven by `tests/behaviour/v1-parity/row-42/row42_dashboard_profiles_test.cpp`.

| File | Cases | v1 behaviour | v1 source (01058c7a; the same at v1.0.80) |
|---|---|---|---|
| `config_lines.json` | 17 | `dashboard [id=<id>] <url> <name>` lines: parsed fields, effective profile id, exact error text with `<path> line <n>: `, good lines kept beside bad | `src/sync/dashboards.cpp` 19-42 (`dashboardProblem`), 44-71 (`parseDashboardLine`); `src/sync/dashboards.h` 19 (`profileId`); `src/server/home.cpp` 296-322 (`readServerConfig`, name then id duplicates); `src/config.cpp` 40-86 (line numbering, trimming); `tests/server/home_test.cpp` 115-122 |
| `profiles.json` | 1 + 5 + 3 | shipped profile (`sprint` by id); tabs a window admits and each tab's look: id selects, rename keeps the look, a copy of an id gets no tab, a name without id is the key (case-sensitive), unlisted is plain; first showable dashboard and its id | `policy/rules/config.json` 93-99; `src/frame_host.cpp` 141-170 (`takeDashboards`); `src/window_app.h` 159-163 (`dashboardStyle`); `src/sync/dashboards.cpp` 73-81 (`boardAddress`); `tests/window/test_frame_host.cpp` 184-200; `tests/window/test_sprint.cpp` 162-170; `docs/ui-configuration.md` 139-180 |
| `profile_validation.json` | 15 | the client profile's `dashboards` map: accepted looks, exact refusal text per bad entry; a repeated name is refused (window: `dashboards needs unique names`; profile import: `duplicate dashboard name "Orders"`) | `src/window_app.cpp` 748-792 (`readSurface`, `whereIs`/`fail` wording); `policy/native/src/lib.rs` 70-113 (`named_dashboards`, `read_config`); `tests/window/test_board.cpp` 551-570 |
| `page_style.json` | 6 exact + 3 fragment | the sheet added to the page: custom style, fit rule for any selector, `@sprint` extras only for `@sprint`, nothing for no profile | `src/sprint.cpp` 187-218 (`dashboardPageStyle`); `tests/window/test_sprint.cpp` 89-115 |
| `look_applies.json` | 10 | the look (script and sheet) applies only to the main document at the configured address (fragment ignored, URL normalized), and only at the pinned origin when `origin` is set | `src/board.cpp` 994-1015 (`documentCommitted`), 113-115 (`withoutFragment`); `src/url_opener.h` 27-40 (`webLink`); `tests/window/test_board.cpp` 551-590, 819-822 |
| `ui_lock.json` | 6 | `nexus_ui` refuses set and unset of `dashboards` and anything under it, naming `locked` and `client profile`; a hand-edited layer holding `dashboards` is refused | `policy/native/src/ui_layer.rs` 24 (`CLIENT_KEYS`), 41 (`LOCKED`), 76-90 (`locked`), 104 (`read_layer`), 375-385; `tests/window/ui_layer_test.cpp` 178-179 |
| `migration.json` | 2 | a v1 server config with #1894 lines carries name, url and id into v2 | `src/sync/dashboards.cpp` 44-71 |

Wire: `SessionsDiff.dashboards[]` gained an optional `id` (`schema/Nexus.schema` 263-268, `src/sync/tables_codec.cpp`
238-241, 319-322); absent means the name, and older readers skip it, so the format number did not move
(`docs/formats.md` 154-163). The fixture states it through `profile_id` in every case rather than as wire bytes.

Not in data: the bundled `@sprint` sheet text and prelude (`src/sprint.cpp` `kSprintRepoLinkStyle`, prelude) are
checked by fragments only; a profile change reloads the selected dashboard document (`src/board.cpp` `offer`, 226-250)
and an iframe gets no injected script, both page-engine behaviour with no v2 page engine to drive yet.
