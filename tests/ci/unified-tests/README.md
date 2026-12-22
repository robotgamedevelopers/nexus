Planted cases for `.github/unified-tests.py --selftest`: each case is the build's `ctest --show-only=json-v1`
(`tests.json`) and ctest's `--output-junit` file (`junit.xml`). `good` passes (a failed test ran; the nightly-labelled
test need not run). `missing` (app_ui_tool_test absent from the run), `disabled`, `notrun`, `none-registered` (only a
nightly test is registered) and `junit-unreadable` (a junit file cut short) are refused.
