# Continue Nexus v2 on a Mac

Start from the shared `v2` branch in a standalone development session. The December 15 desktop integration includes the 31 completed acceptance packs, the v1.0.73 source sync, and the stop rule for held peer mail. Keep the running v1 installation separate.

## First live conversation

Use a Mac with Xcode, CMake, Ninja, Cargo and the provider CLIs. From the repository root, build and run the focused offline checks in a fresh build directory.

```sh
cmake -S . -B build-v2 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_SYSROOT="$(xcrun --sdk macosx --show-sdk-path)"
cmake --build build-v2 --target application nexus_unified_client_app \
  app_engine_first_turn_desktop_test app_engine_desktop_two_session_switch_test
ctest --test-dir build-v2 --output-on-failure \
  -R '^(macos_nexus_app_interactive_startup|app_engine_first_turn_desktop_test|app_engine_desktop_two_session_switch_test)$'
```

The startup check runs the paired processes headlessly. The two conversation tests use mock providers. For the interactive check, use a separately enrolled v2 state directory with a Claude AI and a Codex AI. Follow [native driver launch](accounts.md#native-v2-driver-launch) for the roster and absolute executable paths. Keep credentials in the provider sign-in flow.

```sh
build-v2/Nexus.app/Contents/MacOS/Nexus --state-dir "${V2_STATE:?Set V2_STATE to the separate v2 state directory}"
```

With permission to use the accounts, send a short prompt to each AI. Switch tabs while a reply streams. Check that each answer reaches its own tab, then quit and reopen with the same state. Verify both transcripts and zero duplicate submissions. Record the build commit, CLI versions, and the first failed step if any. This live check is outstanding.

## Remaining work

Start with the first failure on that path. Check real provider sign-in failures against the sign-in hold and verify that usage reaches the window. Review [the parity audit](v2-v1-parity.md) and [port inventory](../PORTS.md) against the current code before acting on historical gaps. Reconcile v1 point releases after 1.0.73 separately. Keep migration and cutover separate from the desktop trial.
