# ![nexus](docs/nexus-banner.png)

> **Branch `v2` status:** `v2` is the rewrite that will replace v1, and it is not ready for daily use. Its default build (`cmake -S . -B build`) on macOS and Linux makes the `core/` kernel, the `app/` engine with `nexus-engine` and the `scripts/` Starlark layer, and on macOS `Nexus.app` (`NEXUS_UNIFIED_ENGINE` in `app/CMakeLists.txt`); the `v2-unified` workflow builds Nexus.app and runs its startup test on every pull request. What it does not yet do is reach parity with v1.0.80: the live desktop checks with real providers are open ([docs/v2-desktop-acceptance.md](docs/v2-desktop-acceptance.md)), its v1 parity is measured by the [parity suites](docs/v2-v1-coverage.md#the-v1-parity-suites-today), and the work to swap v1 for v2 is gates 0 to 6 of [docs/ROADMAP.md](docs/ROADMAP.md#swap-v1-for-v2-the-fixes-required-in-order). To install nexus today, use branch `main` (v1); `-DNEXUS_V1_LEGACY=ON` configures the v1 tree from this branch instead. For the in-progress v2 build and fresh-Mac steps, see [docs/setup.md](docs/setup.md#setting-up-nexus-v2-on-a-fresh-mac-in-progress).

**Talk to all your AIs in one keyboard-driven window.** On macOS, press ⌘-tilde (the key left of 1) and your AIs are right there; on Linux and Windows, Alt-tilde. Open a new terminal with ⌘-t (Alt-t). Switch tabs with ⌘-1/2/3 (Alt-1/2/3). Hide the overlay with ESC. Type `/help` in any AI’s prompt for more keyboard shortcuts and slash commands.

To install nexus, say this to your AI:

`Please set up https://github.com/robotgamedevelopers/nexus on this machine so I can talk with you there`

Your AI follows the [setup instructions](docs/setup.md) and does everything for you on macOS, Linux or Windows.

It asks you one question: whether it should be [admin or sandboxed](docs/setup.md#admin-or-sandboxed-the-one-choice-for-each-ai). Admin runs as you, with your credentials, and can administer the machine and your fleet for you. Sandboxed is walled off from your keys and files. The AI that installs nexus is admin by default, and every AI you add after it is sandboxed. You can change this after install so all AIs are sandboxed if you prefer.

[Using nexus](docs/README.md) · [Customize your client](docs/policy.md) · [Supported harnesses](drivers/rpc/README.md)
