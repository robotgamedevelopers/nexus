// Unit tests of the one program's modes (src/launch_mode.h): which mode a start is, from argv[0]'s name and the first
// argument, and the arguments the mode then takes. Logic only: no process is started.

#include <cstdio>
#include <string>
#include <vector>

#include "launch_mode.h"

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool is(const Launch& l, LaunchMode mode, int skip) {
    return l.mode == mode && l.skip == skip;
}

// The arguments the mode sees, as strings.
std::vector<std::string> seen(std::vector<std::string> args) {
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    const Launch l = launchModeOf(args[0], args.size() > 1 ? args[1] : std::string());
    int n = 0;
    char** out = modeArguments(l, int(args.size()), argv.data(), &n);
    std::vector<std::string> result;
    for (int i = 0; i < n; ++i) result.push_back(out[i]);
    return result;
}

// Whether the program, started with these arguments, is asked only for its version.
bool versionRequested(std::vector<std::string> args) {
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    const Launch l = launchModeOf(args[0], args.size() > 1 ? args[1] : std::string());
    int n = 0;
    char** out = modeArguments(l, int(args.size()), argv.data(), &n);
    return isVersionRequest(l, n, out);
}

} // namespace

int main() {
    const std::string app = "/Users/me/.nexus/server/current/Nexus.app/Contents/MacOS/Nexus";
    // The window: no argument (Finder, the Dock, the client's launch agent), its options, or what macOS adds.
    CHECK(is(launchModeOf(app, ""), LaunchMode::Client, 0));
    CHECK(is(launchModeOf(app, "--server"), LaunchMode::Client, 0));   // the window's own --server HOST
    CHECK(is(launchModeOf(app, "--windowed"), LaunchMode::Client, 0));
    CHECK(is(launchModeOf(app, "-psn_0_12345"), LaunchMode::Client, 0));
    CHECK(is(launchModeOf("nexus", "serve"), LaunchMode::Client, 0));   // a verb needs the server word
    // The server: the server word, or the compatibility name whatever follows.
    CHECK(is(launchModeOf(app, "server"), LaunchMode::Server, 1));
    CHECK(is(launchModeOf("/srv/current/bin/nexus", "server"), LaunchMode::Server, 1));
    CHECK(is(launchModeOf("/Users/me/.local/bin/nexus-server", "serve"), LaunchMode::Server, 0));
    CHECK(is(launchModeOf("nexus-server", ""), LaunchMode::Server, 0));
    CHECK(is(launchModeOf("/x/nexus-server-old", "serve"), LaunchMode::Client, 0));
    // No ui word: the customization layer is nexus_ui's, by talking with your AI (Glenn, 2026-12-05), never a command.
    CHECK(is(launchModeOf(app, "ui"), LaunchMode::Client, 0));
    CHECK(is(launchModeOf("nexus-server", "ui"), LaunchMode::Server, 0));
    CHECK(is(launchModeOf("nexus-ui", "show"), LaunchMode::Client, 0));
    // In-app sign-in's helper, under its name or a browser's, as the sign-in's PATH links it.
    CHECK(is(launchModeOf("/b/bin/nexus-signin-open", "https://example.test/x"), LaunchMode::SigninOpen, 0));
    for (const char* browser : kBrowserNames) {
        CHECK(is(launchModeOf(browser, "https://example.test/x"), LaunchMode::SigninOpen, 0));
        CHECK(is(launchModeOf(std::string("/tmp/signin/bin/") + browser, ""), LaunchMode::SigninOpen, 0));
    }
    CHECK(is(launchModeOf("/usr/bin/openssl", ""), LaunchMode::Client, 0));
    // The relay, under its name.
    CHECK(is(launchModeOf("/home/me/.local/bin/nexus-link-relay", "--local"), LaunchMode::LinkRelay, 0));
    CHECK(programName("/a/b/c") == "c" && programName("c") == "c" && programName("/a/b/").empty());

    // What each mode then sees: the server word gone, argv[0] first; anything else untouched.
    CHECK((seen({app, "server", "serve", "--dir", "/d"}) == std::vector<std::string>{app, "serve", "--dir", "/d"}));
    CHECK((seen({app, "server"}) == std::vector<std::string>{app}));
    CHECK((seen({"nexus-server", "server", "serve"}) == std::vector<std::string>{"nexus-server", "server", "serve"}));
    CHECK((seen({"nexus-server", "status"}) == std::vector<std::string>{"nexus-server", "status"}));
    CHECK((seen({app, "--windowed"}) == std::vector<std::string>{app, "--windowed"}));
    CHECK((seen({app}) == std::vector<std::string>{app}));
    // No ui word any more: the window sees what it was given, untouched.
    CHECK((seen({app, "ui", "show"}) == std::vector<std::string>{app, "ui", "show"}));

    // `--version` and `-V`, alone, in the window or the server; anything else is the mode's own to refuse.
    CHECK(versionRequested({app, "--version"}) && versionRequested({app, "-V"}));
    CHECK(versionRequested({"nexus-server", "--version"}) && versionRequested({app, "server", "--version"}));
    CHECK(!versionRequested({app}) && !versionRequested({app, "--bogus"}) && !versionRequested({app, "-v"}));
    CHECK(!versionRequested({app, "--version", "x"}) && !versionRequested({app, "--windowed", "--version"}));
    CHECK(!versionRequested({app, "server"}) && !versionRequested({app, "server", "serve", "--version"}));
    CHECK(!versionRequested({"nexus-signin-open", "--version"}) && !versionRequested({"nexus-link-relay", "-V"}));

    if (failures != 0) {
        std::fprintf(stderr, "launch_mode_test: %d failed\n", failures);
        return 1;
    }
    std::printf("launch_mode_test: ok\n");
    return 0;
}
