# v1 parity acceptance test: PORTS row 52

Automatic config pushes are deferred during macOS background startup (v1.0.72, PR #1764, main `30a4f4281`).
Fixture: `tests/fixtures/v1-parity/row-52/cases.tsv` (5 cases, 52 steps; sources in its README).

`row52_startup_push_deferral_test <cases.tsv> <scratch>` replays each case's steps against v2's config repository
and compares every answer to the fixture's text. Remotes are local bare repositories; no network or credentials.

Status on v2 (2542e007f): expected FAIL, all 5 cases. v2's `app/` has no config repository and no automatic push of
it (no `app/edges/config_repo.h`; `nexus-server config remote` exists only in the legacy `src/` tree), so the test's
adapter reports each case unported. It is not wired into the top-level build; a port adds the subdirectory and
`row52_adapter.h` (a `make_repo(dir, remote)` returning a `Row52Repo` over v2's repository).
