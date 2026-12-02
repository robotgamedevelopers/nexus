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
    // The customization layer's verbs: the ui word, never a program of its own.
    CHECK(is(launchModeOf(app, "ui"), LaunchMode::Ui, 1));
    CHECK(is(launchModeOf("/srv/current/bin/nexus", "ui"), LaunchMode::Ui, 1));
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
    CHECK((seen({app, "ui", "show", "ui_style.body_size"}) == std::vector<std::string>{app, "show", "ui_style.body_size"}));

    // The AI launcher's line (launcherWords): every form the program starts the launcher from, written out by hand
    // from nexus_main.cpp and nexusServerMain (the server word taken once by the mode, once more by the server), and
    // the forms it does not. The words before the launcher are wrappers; `at` is where the launcher's program is.
    struct Line {
        std::vector<std::string> argv;
        std::size_t at;
        std::size_t words;
    };
    const std::string mac = "/Applications/Nexus.app/Contents/MacOS/Nexus";
    const Line lines[] = {
        {{"/s/current/bin/nexus-server", "launch", "ai-driver"}, 0, 2},
        {{"/s/current/bin/nexus-server", "server", "launch", "ai-driver"}, 0, 3},
        {{"/s/current/bin/nexus", "server", "launch", "primary-driver"}, 0, 3},
        {{mac, "server", "launch", "ai-driver"}, 0, 3},
        {{mac, "server", "server", "launch", "ai-driver"}, 0, 4},
        {{"nexus-server", "launch"}, 0, 2},
        {{"/w/with-push-guard", "/s/current/bin/nexus-server", "launch", "ai-driver"}, 1, 2},
        {{"/w/with-push-guard", mac, "server", "launch"}, 1, 3},
        // Not the launcher: the window under another name takes `launch` for nothing of its own; nexus-server takes the
        // server word once; a helper's name is the helper whatever follows; a verb other than launch.
        {{"/s/current/bin/nexus", "launch", "ai-driver"}, 0, 0},
        {{mac, "launch", "ai-driver"}, 0, 0},
        {{"/s/current/bin/nexus-server", "server", "server", "launch"}, 0, 0},
        {{"/b/nexus-signin-open", "server", "launch"}, 0, 0},
        {{"/usr/bin/open", "server", "launch"}, 0, 0},
        {{"/b/nexus-link-relay", "server", "launch"}, 0, 0},
        {{"/s/current/bin/nexus-server", "serve", "launch"}, 0, 0},
        {{"/s/current/bin/nexus", "server", "serve"}, 0, 0},
        {{"/s/venv/bin/python", "-I", "-m", "nexus_policy", "ai-driver"}, 0, 0},
        {{"/s/current/bin/nexus-server"}, 0, 0},
        {{"/s/current/bin/nexus", "server"}, 0, 0},
    };
    for (const Line& l : lines) {
        const std::size_t got = launcherWords(l.argv, l.at);
        if (got != l.words) {
            std::fprintf(stderr, "launcherWords(%s ..., %zu) = %zu, wanted %zu\n", l.argv[l.at].c_str(), l.at, got,
                         l.words);
            ++failures;
        }
        // The same answer from the program's own steps: the mode by name and first word, its arguments, and the
        // server's own server word, then `launch` as the server's verb.
        std::vector<std::string> rest(l.argv.begin() + static_cast<std::ptrdiff_t>(l.at), l.argv.end());
        const Launch mode = launchModeOf(rest[0], rest.size() > 1 ? rest[1] : std::string());
        std::vector<std::string> server = seen(rest);
        if (server.size() >= 2 && server[1] == kServerModeWord) server.erase(server.begin() + 1);
        const bool runs = mode.mode == LaunchMode::Server && server.size() >= 2 && server[1] == kLauncherWord;
        CHECK(runs == (l.words != 0));
    }
    // Past the end, nothing.
    CHECK(launcherWords({"/s/current/bin/nexus-server", "launch"}, 2) == 0);

    if (failures != 0) {
        std::fprintf(stderr, "launch_mode_test: %d failed\n", failures);
        return 1;
    }
    std::printf("launch_mode_test: ok\n");
    return 0;
}
