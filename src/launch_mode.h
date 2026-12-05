// What one start of the one program, nexus, is (docs/builds.md "One program"): the window (client mode, the default),
// the server (`nexus server <verb> ...`, or the compatibility name nexus-server), or one of the two small helpers the
// server and the window's link run as children of this same program: in-app sign-in's stand-in for a browser
// (nexus-signin-open, and the browser names it answers to on a sign-in's PATH) and the window's link inside WSL2
// (nexus-link-relay). One program means one code-signing identity: on macOS a privacy grant made once to Nexus.app
// covers every mode (cmake/macos_signing.cmake). Pure: the decision from the program's name and its first argument.

#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

// The word that puts the program in server mode: `nexus server serve --dir DIR`. The window takes no positional
// argument (its options all start with `-`), so the word cannot be taken for one of them.
inline constexpr std::string_view kServerModeWord = "server";
// The word for the window's customization layer: `nexus ui show`, `nexus ui set <key> <value> ...` (src/ui_tool.cpp).
// A verb of the one program, never a program of its own (Glenn, 2026-11-30: "The whole point is Nexus is single
// executable").
inline constexpr std::string_view kUiModeWord = "ui";
// The compatibility name: a link of this name to the program runs it in server mode, so the launch agents, unit files,
// ~/.local/bin/nexus-server and the scripts that call nexus-server keep working.
inline constexpr std::string_view kServerName = "nexus-server";
inline constexpr std::string_view kSigninOpenName = "nexus-signin-open";
inline constexpr std::string_view kLinkRelayName = "nexus-link-relay";
// The names in-app sign-in links the helper under, first on the sign-in program's PATH (server/signin_runner.cpp): a
// program that opens a browser by one of them reaches the helper, which is this program under that name.
inline constexpr const char* kBrowserNames[] = {"open", "xdg-open", "wslview", "sensible-browser", "www-browser",
                                                "x-www-browser"};

enum class LaunchMode { Client, Server, SigninOpen, LinkRelay, Ui };

struct Launch {
    LaunchMode mode = LaunchMode::Client;
    // How many arguments after argv[0] the mode does not see: 1 for the server or ui word, else 0.
    int skip = 0;
};

// Whether this program has the window (src/nexus_main.cpp says, from how it was built: on Linux a build with
// -DNEXUS_WINDOW=ON has it and a server's build does not). False until main() says, as in a test's own program.
bool programHasWindow();
void setProgramHasWindow(bool has);

// The last part of a path (after the last `/`, and `\` on Windows).
std::string_view programName(std::string_view argv0);

// The mode from argv[0] and argv[1] (empty when there is none). By name first: nexus-server is the server, whatever
// follows; nexus-signin-open, or a browser's name (`open`, `xdg-open`, ...: the names in-app sign-in puts it on a PATH
// under), is the sign-in helper; nexus-link-relay is the relay. Otherwise the server word as the first argument is the
// server, the ui word the customization layer's verbs, and anything else (no argument, or the window's options, or what Finder adds) is the window.
Launch launchModeOf(std::string_view argv0, std::string_view argv1);

// argv as the mode takes it: without the `launch.skip` arguments after argv[0] (the server word), argv[0] first.
// Rewrites argv in place; `*count` gets the new argc.
char** modeArguments(const Launch& launch, int argc, char** argv, int* count);

// The verb of the server mode that is the AI launcher (src/server/launcher.h, docs/launcher.md): `nexus server launch`,
// `nexus-server launch`.
inline constexpr std::string_view kLauncherWord = "launch";

// How many words of `argv`, from `argv[at]` on, start this program's AI launcher, decided as the program decides it
// when started with them (launchModeOf, then the server mode's own server word, src/server/main.cpp
// nexusServerMain): 2 for `.../nexus-server launch`; 3 for `.../nexus-server server launch` and for
// `.../<name> server launch` under any name that is not a helper's (`.../Nexus.app/Contents/MacOS/Nexus server
// launch`); 4 for `.../<name> server server launch`; 0 for anything else. The one recogniser of a launcher line: the
// bus roster (src/server/bus_grants.cpp) asks it.
std::size_t launcherWords(const std::vector<std::string>& argv, std::size_t at);

} // namespace nexus
