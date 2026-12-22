# ![nexus](docs/nexus-banner.png)

> **Branch `v2` status:** `v2` is under active development and **does not yet build a real interactive `Nexus.app` window or end-to-end install by default** (default builds compile the `core/` kernel, `app/` engine libraries, `scripts/` Starlark layer, and mock-backed verification targets; interactive app and fresh-Mac install are tracked as L3–L6 in [docs/ROADMAP.md](docs/ROADMAP.md)). To build and install the current interactive app, use branch `main` (v1) or pass `-DNEXUS_V1_LEGACY=ON`. For the in-progress v2 build and fresh-Mac setup steps, see [docs/setup.md#setting-up-nexus-v2-on-a-fresh-mac-in-progress](docs/setup.md#setting-up-nexus-v2-on-a-fresh-mac-in-progress).

**Talk to all your AIs in one keyboard-driven window.** On macOS, press ⌘-tilde (the key left of 1) and your AIs are right there; on Linux and Windows, Alt-tilde. Open a new terminal with ⌘-t (Alt-t). Switch tabs with ⌘-1/2/3 (Alt-1/2/3). Hide the overlay with ESC. Type `/help` in any AI’s prompt for more keyboard shortcuts and slash commands.

To install nexus, say this to your AI:

`Please set up https://github.com/robotgamedevelopers/nexus on this machine so I can talk with you there`

Your AI follows the [setup instructions](docs/setup.md) and does everything for you on macOS, Linux or Windows.

It asks you one question: whether it should be [admin or sandboxed](docs/setup.md#admin-or-sandboxed-the-one-choice-for-each-ai). Admin runs as you, with your credentials, and can administer the machine and your fleet for you. Sandboxed is walled off from your keys and files. The AI that installs nexus is admin by default, and every AI you add after it is sandboxed. You can change this after install so all AIs are sandboxed if you prefer.

[Using nexus](docs/README.md) · [Customize your client](docs/policy.md) · [Supported harnesses](drivers/rpc/README.md)
