Planted cases for `.github/unified-tests.py --selftest`: each case is the build's `ctest --show-only=json-v1`
(`tests.json`) and ctest's `--output-junit` file (`junit.xml`), judged against `policy.txt` (floor 3, one test allowed
the nightly label). `good` passes (a failed test ran; the listed nightly test need not run). Refused: `missing`
(app_ui_tool_test absent from the run), `disabled`, `notrun`, `none-registered` (only a nightly test is registered),
`junit-unreadable` (a junit file cut short), `junit-missing` (no junit file), `nightly-unlisted` (a test labelled
nightly that the list does not name) and `below-floor` (two tests not labelled nightly, under the floor of three).
