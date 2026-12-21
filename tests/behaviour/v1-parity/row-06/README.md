# Catalog refresh parity

The row 06 test runs the seven cases in
`tests/fixtures/v1-parity/row-06/catalog_cases.json` on all five harnesses.
It checks discovery calls, returned models, persisted timestamps, account
isolation and the driver format stamp. The update-during-start case also
checks that an update during discovery prevents publishing a stale result.

Run `ctest -R '^v1_parity_row06$' --output-on-failure` in a build configured
with the parity suite, or pass a fixture path to `v1_parity_row06_test`.
