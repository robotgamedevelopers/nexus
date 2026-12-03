# ![nexus](docs/nexus-banner.png)

**Talk to all your AIs in one keyboard-driven window.** On macOS, press ⌘-tilde (the key left of 1) and your AIs are right there; on Linux and Windows, Alt-tilde. Open a new terminal with ⌘-t (Alt-t). Switch tabs with ⌘-1/2/3 (Alt-1/2/3). Hide the overlay with ESC. Type `/help` in any AI’s prompt for more keyboard shortcuts and slash commands.

**Point your AI at this repo and ask them to “Set up nexus on this machine so I can talk with you there.”** nexus runs on macOS, Linux and Windows. The window runs on macOS, on a Linux desktop with a Wayland session, and on Windows, where the window is native and the server runs in WSL2 ([Windows](docs/windows.md)); on a Linux machine with no desktop nexus runs the server, which a window on another machine connects to.

Your AI follows the [setup instructions](docs/setup.md): the prerequisites, the build, and one command, `build/nexus-server setup`, which does the rest on macOS, on Linux (desktop or server) and on Windows (run inside WSL2). Nothing is staged or placed by hand.

[Using nexus](docs/README.md) · [Customize your client](docs/policy.md) · [Supported harnesses](drivers/rpc/README.md) · [Windows](docs/windows.md)
