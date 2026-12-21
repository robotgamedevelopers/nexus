# Accept Nexus v2 for daily use on a Mac

Use the exact candidate revision, a logged-in macOS GUI session, approved test accounts and disposable projects. Keep v1 running with its own data.

## Offline checks

Use Xcode and the macOS SDK, CMake 3.28 or later, Ninja, Cargo, rustc and cached locked Rust dependencies. From the candidate checkout:

```sh
git rev-parse HEAD
sw_vers
uname -m
xcodebuild -version
cmake -S . -B build-v2 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_SYSROOT="$(xcrun --sdk macosx --show-sdk-path)" \
  -DNEXUS_MAC_SIGN_IDENTITY=-
cmake --build build-v2 --target application nexus_unified_client_app \
  app_engine_first_turn_desktop_test app_engine_desktop_two_session_switch_test app_engine_desktop_dual_provider_test app_engine_bridge_test
ctest --test-dir build-v2 --no-tests=error --output-on-failure \
  -R '^(macos_nexus_app_interactive_startup|app_engine_first_turn_desktop_test|app_engine_desktop_two_session_switch_test|app_engine_desktop_dual_provider_test|app_engine_bridge_test)$'
```

Require all five checks to pass. Startup checks a fresh store, headless local IPC and a nonblank child IOSurface. The dual-provider test runs separate scripted Codex and Claude processes and reopens the conversations. The bridge test exercises driver reuse within a single parent process. These checks leave provider enrollment and upgrades across processes open. Keep `build-v2/Testing/Temporary/LastTest.log` for failures. Ad hoc signing avoids v1's automatic signing setup. A fresh-install trial still needs to check stable signing and macOS privacy permissions. [Desktop handoff](v2-desktop-handoff.md) · [Startup fixture](../app/engine/macos_local_pair_test.cmake)

## Live desktop

Set `V2_STATE` to an absolute directory outside the running v1 installation and its data, including any custom state paths. Configure two differently named AIs with Claude and Codex default accounts in `nexus-config/accounts.json` and `nexus-config/ais.json`. Include an admin AI for the settings check. In `nexus-config/driver-launch.json`, map `claude` and `codex` to the absolute vendor executable paths and record each executable's `--version`. The two accounts must already be enrolled through the vendor flow within this state's `accounts/<account>/` directory. If enrollment cannot be completed, mark that provider's trial blocked. [Native driver launch](accounts.md#native-v2-driver-launch)

```sh
build-v2/Nexus.app/Contents/MacOS/Nexus --no-overlay \
  --state-dir "${V2_STATE:?Set V2_STATE to the independently enrolled v2 state directory}"
```

Require a usable window with both named tabs. A blank frame, Rescue View, wrong roster or child startup failure fails this check. Capture the first `Nexus.app:` error from the launch terminal. The ordinary window avoids competing with v1 for the hotkey. In a separate slot without that conflict, launch without `--no-overlay` and verify the hotkey toggles the overlay while preserving the active tab and draft. [Mac launcher](../app/engine/macos_client_main.mm)

| Check | Pass condition |
| --- | --- |
| Stream and switch | Give each AI a different harmless codeword and request a reply long enough to switch away mid-stream. Observe partial text before completion. Each prompt and completed reply appears once in its own tab. Background completion leaves focus where the person put it. |
| Tools, trace and usage | In each AI's `work/<ai>/`, ask it to create a unique scratch file and read it back. Check the disk bytes, visible tool rows and usage attributed to the right tab and account. Verify each independently. The baseline session projection omits tool rows even when a tool runs. |
| Quit and reopen | Reopen the same state, verify both ordered transcripts and ask each AI for its original codeword without repeating it. A duplicate send or a fresh provider thread fails even if the old transcript is visible. |
| Composer | Check Enter to hold, empty Enter to release, Command–Enter to include the draft and Shift–Enter to insert a newline. Switch tabs with distinct drafts and verify nothing is sent or routed to the wrong tab. The baseline routes Return and Command–Return through the same submit path. |
| Stop and restart | Use `/stop` during streaming with a second person prompt queued. Require a sealed partial reply, queue cleared, no timer rearm and test peer mail held. Run `/restart` and verify the next deliberate person prompt precedes the held mail. The other tab keeps its draft, transcript and context. Record Command–Escape separately from `/stop`. |
| Sign-in recovery | Exercise missing or expired sign-in for each provider on a disposable test account with a distinctive pending prompt. Require an account-specific hold, no retry loop and a working other account. After approved sign-in, verify exactly one execution in the same conversation. Codex generic failures warrant attention because the manager only holds on `NoCredential`. |
| Sleep and recovery | Sleep and wake once while idle with a draft and once while streaming. Separately interrupt and restore the provider network. Require the same draft, session and transcript, with each accepted turn accounted for once. Wi-Fi loss exercises provider connectivity. Local IPC child failure is a separate event and currently leads to Rescue. Record any required relaunch. |
| Live settings | Ask the admin AI to apply an allowed visible setting through `nexus_ui`, then request an invalid edit. Require live adoption, a refusal to the requesting AI only and retention of the last valid setting. Reopen and undo the change. |

The December 21 integrated build passed 205 selected Linux checks. Its separate frozen v1 comparisons include Stop 101/102, Restart 8/14 and UI 54/60. The live Mac checks remain open. [Coverage ledger](v2-v1-coverage.md#december-21-integrated-build) · [Composer contract](ui-configuration.md) · [Engine](../app/engine/engine.cpp) · [Session manager](../app/drivers/sessions.cpp)

## Travel link

Use a matched revision on both machines. From the top-level candidate checkout run

```sh
cmake --build build-v2 --target nexus-engine
(cd gateway && NEXUS_TEST_ENGINE="$PWD/../build-v2/nexus-engine" go test -race -count=1 -v .)
```

Require the engine case to run and pass. It checks synthetic accepted-turn recovery with direct UDP and WebSocket upgrade unavailable and HTTPS interrupted. Rerun the Mac offline and live checks on the same merged revision. The ordinary desktop uses paired local IPC.

For an approved travel trial, use a separate paired test store and one existing test session. Confirm direct SSP, then gateway fallback. End the client after acceptance and before the reply, then fetch the completed reply via `text-client --read-latest` once it settles. Match the test marker and verify one submission in the server transcript. The latest reply can be from an earlier turn. Check the session before repeating an uncertain send. The text path carries completed person-turn replies for one session. Use the candidate's gateway README for endpoint commands.

### Persistent remote desktop

Build `nexus_unified_client_app` and `nexus-engine` on macOS. Run `macos_nexus_app_remote_window` through CTest for the bundled headless frame check. Run the [isolated restart tests](../gateway/README.md#verify-locally) separately.

For the fleet check, pair a [test desktop](../gateway/README.md#paired-mac-desktop) on the remote Mac with Studio. Keep the travelling window open with peer folding enabled. Select the allowed session, leave a draft in a second tab and submit a uniquely marked prompt. Interrupt only a dedicated test client connection. Restart the client Tailscale node and wait for recovery without relaunch. Require the selected session, second draft, one driver submission and one reply. Use synthetic peer text to compare the decoded sync output before rendering in folded and full modes. Only the full view should include the ordinary peer exchange. Record the tested route and elapsed outage. Keep this separate from evidence of an actual satellite trip.

## Evidence

Record the full commit, build options, macOS and CLI versions, pass/fail/blocked status per check, tab and turn labels and first relevant redacted error. Keep credentials and pairing material out of the record. Daily-use acceptance applies to that revision and setup. Migration and rollback require a disposable rehearsal with current v1 data before cutover. [Cutover gates](v2-v1-coverage.md#what-would-let-us-switch)
