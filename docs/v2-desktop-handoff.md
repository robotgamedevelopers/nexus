# Continue Nexus v2 on a Mac

Start from the shared `v2` branch in a standalone development session. The December 15 desktop integration includes the 31 completed acceptance packs, the v1.0.73 source sync, and the corrected test expectations for held peer mail. Keep the running v1 installation separate.

## First live conversation

Use a Mac with Xcode, CMake, Ninja, Cargo, rustc and cached locked Rust dependencies, plus the provider CLIs. If `cargo metadata --locked --offline --filter-platform <triple> --manifest-path app/starlark/rust/Cargo.toml` cannot see the locked crates for the target being built, fetch that target once with `cargo fetch --locked --target <triple> --manifest-path app/starlark/rust/Cargo.toml`, then configure again. The same check covers the other v2 cargo crates. Or get every v2 crate's locked sources for every platform at once, from the clone's own remote and not crates.io: `git -c lfs.fetchexclude= lfs pull --include=vendor/crates/crates.tar`; configure then checks each crate against its Cargo.lock checksum and builds every crate from that archive with no network (`cmake/cargo_vendor.cmake`). From the repository root, build and run the focused offline checks in a fresh build directory.

```sh
cmake -S . -B build-v2 -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_SYSROOT="$(xcrun --sdk macosx --show-sdk-path)"
cmake --build build-v2 --target application nexus_unified_client_app \
  app_engine_first_turn_desktop_test app_engine_desktop_two_session_switch_test app_engine_desktop_dual_provider_test app_engine_bridge_test
ctest --test-dir build-v2 --output-on-failure \
  -R '^(macos_nexus_app_interactive_startup|app_engine_first_turn_desktop_test|app_engine_desktop_two_session_switch_test|app_engine_desktop_dual_provider_test|app_engine_bridge_test)$'
```

The startup check runs the paired processes headlessly. The dual-provider test launches synthetic Codex and Claude subprocesses and verifies both conversations after the engine reopens. The bridge test checks that a quiescent driver keeps its PID when two engine instances share the same parent process. A full application swap still needs separate verification. For the interactive check, use a separately enrolled v2 state directory with a Claude AI and a Codex AI. Follow [native driver launch](accounts.md#native-v2-driver-launch) for the roster and absolute executable paths. Keep credentials in the provider sign-in flow.

```sh
build-v2/Nexus.app/Contents/MacOS/Nexus --state-dir "${V2_STATE:?Set V2_STATE to the separate v2 state directory}"
```

With permission to use the accounts, send a short prompt to each AI. Switch tabs while a reply streams. Check that each answer reaches its own tab, then quit and reopen with the same state. Verify both transcripts and zero duplicate submissions. Record the build commit, CLI versions, and the first failed step if any. This live check is outstanding.

## Remaining work

Start with the first failure on that path. Check real provider sign-in failures against the sign-in hold and verify that usage reaches the window. Review [the parity audit](v2-v1-parity.md) and [port inventory](../PORTS.md) against the current code before acting on historical gaps. Use the [v1 coverage ledger](v2-v1-coverage.md) for changes after 1.0.73 and the latest broker comparisons. Keep migration and cutover separate from the desktop trial.

On the December 21 integration branch, repeat stop and restart with two named tabs. Confirm that a stopped turn cannot rearm a timer, the next person prompt precedes held mail, and the other tab keeps its context. Check the [remaining v1 differences](v2-v1-coverage.md#the-v1-parity-suites-today) before trusting the offline results for daily use.

## Integration notes for December 15

The [port inventory](../PORTS.md) measures the earlier sync baseline. The [port heads](v2-port-heads.tsv) pin the 28 remaining Rowan branch tips outside the desktop history at 00a919218. Each line gives a commit and its branch. Compare the relevant files before applying anything. For example, the stop fixture already matches the fix-stop tip, and the desktop carries its own usage changes.

The desktop clears the human queue on stop. The full stopped-recipient and restart ports still need reconciliation across the bus, driver and cursor. Preserve held peer mail until the person prompts first. The workspace tools port needs the nexus-tools and nexus-nova executables packaged alongside the broker before its replay can pass. Keep the registry port out until its output masking is verified.

The normal build includes the usage and committed-journal tests. The optional parity suite also exercises unfinished ports and has known failures. Use a separate build directory.

```sh
cmake -S . -B build-parity -DNEXUS_V1_PARITY_TESTS=ON
cmake --build build-parity
ctest --test-dir build-parity -L v1-parity --output-on-failure
```

Journal protection records the acknowledged length and sequence. On the Studio the synthetic median commit rose from 0.54 ms to 1.83 ms. Recheck this cost on the target workload. A writable open enrolls a valid legacy journal. It cannot infer data already missing before enrollment.

## A window on another machine

The window of one Mac can show the server of another. On the window's machine, name the server in `~/.nexus/client/config`, as v1 did, and start nexus again:

```
server studio
```

The window runs `core link` there over ssh once, with no password prompt, and then speaks UDP to the server on a port and a key made for it alone. A name `ssh` knows will do; `localhost`, or no line, is this machine's own server. The server must be running: the window starts none, and asks again by itself, at first after a quarter of a second and then every four seconds. `server-command <words>` runs something else there in place of `core link`; it must print the same one line.

The server's end is `app/engine/window_door.h`, the window's `app/engine/remote_link.h`, and `app_engine_desktop_remote_window_test` runs both.

Each server has a folder of its own beside the settings, `~/.nexus/client/servers/<host>-<digest>/`: the words not sent yet, the prompts with no answer yet, and the tabs. Naming another server starts from that server's folder; nothing meant for one is sent to another.

A core's sockets answer the login that runs it and no other, root included: `core status`, `core swap` and `core link` are run as the person whose core it is (`sudo -u <person>` from root).
