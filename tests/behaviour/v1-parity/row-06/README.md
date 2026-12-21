# v1 parity behaviour test, PORTS row 6

`catalog_refresh_test.cpp` runs v1's catalog-refresh corpus (`tests/fixtures/v1-parity/row-06/`, from PR #1733) on
all five harnesses against v2's `ModelCatalogStore` (`app/drivers/adapters.{h,cpp}`) and prints one PASS/FAIL line per
(harness, case), naming the v1 input v2 lacks for each failure.

Expected on v2 at 2542e007f: 10 of 35 pass, exit 1.

| case | v1 | v2 today | why |
|---|---|---|---|
| reuse before expiry | reuse | reuse | pass |
| expire at one day | refresh | refresh | pass |
| clock moved back | refresh | reuse | `needs_refresh` returns false when now < refreshed_at |
| different account | refresh | reuse | rows keyed by harness only, no account |
| update before start | refresh | reuse | no /update refresh generation on the row or the session |
| update during start | no refresh | refresh | no generation captured before initialize |
| older driver format | refresh | reuse | no format stamp on the row |

Not wired into the build: hooking it in is one line in the root `CMakeLists.txt` (outside this path), inside the
`UNIFIED` block after `add_subdirectory(scripts)`:

    add_subdirectory(tests/behaviour/v1-parity/row-06)

Run without CMake: `v1_parity_row06_test <repo>/tests/fixtures/v1-parity/row-06/catalog_cases.json`.
