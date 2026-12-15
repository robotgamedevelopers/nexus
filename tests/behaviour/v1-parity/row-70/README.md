# v1 parity test: PORTS row 70 (renderer update library validation)

Fixture: `tests/fixtures/v1-parity/row-70/` (its README cites main `01058c7a` lines for every case).

- `signing_check.cmake` (`v1_parity_row70_signing`): runs v2's `core/cmake/macos_signing.cmake` in script mode with a
  recording codesign, once per build kind in `signing.tsv`. It checks that `nexus_core_sign_program` signs
  `application`, `nexus-engine` and `nexus_unified_client_app` with `--options runtime,library` on a team build and
  without library validation on local and ad hoc builds, never with `--entitlements`. On a team build, `application`'s
  section layout must be inspected before it is signed, and `nexus_renderer_layout_error` must give v1's verdicts for
  `sections.tsv`. No compiler is needed, and nothing is signed.
- `reload_gate_test.cpp` (`v1_parity_row70_reload_gate`): drives the reload gate with `reload-cases.tsv` (9 cases)
  and the bounded CodeDirectory parse with `code-directory.tsv` (72 cases).

## The v2 seam the C++ test expects

`app/runtime/module_checks.h`, a C++17 port of v1's `src/client_module_checks.h`:

```cpp
namespace nexus::app::runtime {
using ModuleHash = std::array<std::uint8_t, 20>;
// {offset, size} of the one primary SHA-256 CodeDirectory in an embedded signature, or nullopt.
std::optional<std::pair<std::size_t, std::size_t>> module_directory(const std::uint8_t* bytes, std::size_t size);
// v1 attemptModule: check, open, check, then on a team build mapped() == verified, then activate.
template <class Check, class Open, class Mapped, class Activate>  // bool(), bool(), optional<ModuleHash>(), Status()
core::platform::Status attempt_module(bool team, const std::optional<ModuleHash>& verified,
                                      Check check, Open open, Mapped mapped, Activate activate);
}
```

If the port chooses other names, edit only the ADAPTER block in `reload_gate_test.cpp`. Until the header exists, the
test still compiles (`__has_include`) and fails, reporting that v2 lacks the gate.

`messages.tsv` holds v1's exact stderr lines. It is reference data for the port. This test does not check those lines,
since v2 reports through `Status` text.
