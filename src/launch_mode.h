// What one start of the one program, nexus, is (docs/builds.md "One program"): the window (client mode, the default),
// the server (`nexus server <verb> ...`, or the compatibility name nexus-server), or one of the two small helpers the
// server and the window's link run as children of this same program: in-app sign-in's stand-in for a browser
// (nexus-signin-open, and the browser names it answers to on a sign-in's PATH) and the window's link inside WSL2
// (nexus-link-relay). One program means one code-signing identity: on macOS a privacy grant made once to Nexus.app
// covers every mode (cmake/macos_signing.cmake). Pure: the decision from the program's name and its first argument.

#pragma once

#include <string>
#include <string_view>

namespace nexus {

// The word that puts the program in server mode: `nexus server serve --dir DIR`. The window takes no positional
// argument (its options all start with `-`), so the word cannot be taken for one of them.
inline constexpr std::string_view kServerModeWord = "server";
// The compatibility name: a link of this name to the program runs it in server mode, so the launch agents, unit files,
// ~/.local/bin/nexus-server and the scripts that call nexus-server keep working.
inline constexpr std::string_view kServerName = "nexus-server";
inline constexpr std::string_view kSigninOpenName = "nexus-signin-open";
inline constexpr std::string_view kLinkRelayName = "nexus-link-relay";
// The names in-app sign-in links the helper under, first on the sign-in program's PATH (server/signin_runner.cpp): a
// program that opens a browser by one of them reaches the helper, which is this program under that name.
inline constexpr const char* kBrowserNames[] = {"open", "xdg-open", "wslview", "sensible-browser", "www-browser",
                                                "x-www-browser"};

enum class LaunchMode { Client, Server, SigninOpen, LinkRelay };

struct Launch {
    LaunchMode mode = LaunchMode::Client;
    // How many arguments after argv[0] the mode does not see: 1 for the server word, else 0.
    int skip = 0;
};

// Whether this program has the window (src/nexus_main.cpp says, from how it was built: on Linux a build with
// -DNEXUS_WINDOW=ON has it and a server's build does not). False until main() says, as in a test's own program.
bool programHasWindow();
void setProgramHasWindow(bool has);

// The window's customization layer (ui_layer.h uiLayerCall), which the server answers nexus_ui with
// (server/ui_call.h): a program with the window gives it in main() (src/nexus_main.cpp); null in one without, whose
// server then refuses nexus_ui saying there is no window here. There is no command for the layer: configuration is by
// talking with your AI (Glenn, 2026-12-05: "Configuration is not done by UI, or by slash commands, but by talking with
// your AI.").
using UiLayerCall = std::string (*)(const std::string& dir, const std::string& request);
UiLayerCall programUiLayer();
void setProgramUiLayer(UiLayerCall call);

// The last part of a path (after the last `/`, and `\` on Windows).
std::string_view programName(std::string_view argv0);

// The mode from argv[0] and argv[1] (empty when there is none). By name first: nexus-server is the server, whatever
// follows; nexus-signin-open, or a browser's name (`open`, `xdg-open`, ...: the names in-app sign-in puts it on a PATH
// under), is the sign-in helper; nexus-link-relay is the relay. Otherwise the server word as the first argument is the
// server, and anything else (no argument, or the window's options, or what Finder adds) is the window.
Launch launchModeOf(std::string_view argv0, std::string_view argv1);

// argv as the mode takes it: without the `launch.skip` arguments after argv[0] (the server word), argv[0] first.
// Rewrites argv in place; `*count` gets the new argc.
char** modeArguments(const Launch& launch, int argc, char** argv, int* count);

// Whether the arguments the mode sees (after modeArguments) are only a request for the version: `--version` or `-V`
// and nothing else, in the window's mode or the server's. The caller prints the version and exits 0 before any window,
// display, lock or state is touched. Any other flag is the mode's own to refuse (the window's usage, exit 2).
bool isVersionRequest(const Launch& launch, int argc, char** argv);

} // namespace nexus
