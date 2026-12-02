# ![nexus](docs/nexus-banner.png)

**Talk to all your AIs in one keyboard-driven window.** On macOS, press ⌘-tilde and your AIs are right there; on a Linux desktop, Alt-tilde. Open a new terminal with ⌘-t (Alt-t). Switch tabs with ⌘-1/2/3 (Alt-1/2/3). Hide the overlay with ESC. Type `/help` in any AI’s prompt for more keyboard shortcuts and slash commands.

**Point your AI at this repo and ask them to “Set up nexus on this machine so I can talk with you there.”** The window runs on macOS and on a Linux desktop with a Wayland session; on a Linux machine with no desktop nexus runs the server, which a window on another machine connects to. Windows is [parked](docs/windows.md).

Your AI follows the [setup instructions](docs/setup.md): the prerequisites, the build, and one command, `build/nexus-server setup`, which does the rest on macOS and on Linux (desktop or server). Nothing is staged or placed by hand.

[Using nexus](docs/README.md) · [Customize your client](docs/policy.md) · [Supported harnesses](drivers/rpc/README.md) · [Windows (parked)](docs/windows.md)
