// Each account's sign-in in a browser of its own (src/signin_browser.h). Unit cases use a fake list of browsers and a
// fake spawn: no browser starts, no time passes, and every file stays in a directory made under the working directory.
// The functional case `spawn` starts a fake browser (a shell script that writes its arguments down) through the real
// spawnDetached and waits for it on the real clock.
//
//   nexus_signin_browser_tests          the unit cases
//   nexus_signin_browser_tests spawn    the functional case

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "signin_browser.h"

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

const std::string kUrl = "https://claude.com/cai/oauth/authorize?code=true&login_hint=a%40example.test&state=fakeSt";

const BrowserCandidate kSafari{"com.apple.Safari", "/Applications/Safari.app"};
const BrowserCandidate kChrome{"com.google.Chrome", "/Applications/Google Chrome.app"};
const BrowserCandidate kFirefox{"org.mozilla.firefox", "/Applications/Firefox.app"};
const BrowserCandidate kArc{"company.thebrowser.Browser", "/Applications/Arc.app"};

// A directory of the test's own under the working directory, gone when the case ends.
struct Scratch {
    std::string dir;
    Scratch() {
        std::string pattern = (std::filesystem::current_path() / "signin-browser-XXXXXX").string();
        dir = ::mkdtemp(pattern.data()) ? pattern : std::string();
    }
    ~Scratch() {
        std::error_code ec;
        if (!dir.empty()) std::filesystem::remove_all(dir, ec);
    }
};

void choosesABrowserThatKeepsProfiles() {
    // The default browser when it can keep a profile; else the first installed one that can; none with Safari alone.
    CHECK(chooseSignInBrowser({kChrome, kFirefox}) == kChrome);
    CHECK(chooseSignInBrowser({kFirefox, kChrome}) == kFirefox);
    CHECK(chooseSignInBrowser({kSafari, kChrome}) == kChrome);
    CHECK(chooseSignInBrowser({kArc, kFirefox}) == kFirefox);
    CHECK(!chooseSignInBrowser({kSafari}));
    CHECK(!chooseSignInBrowser({}));
    CHECK(!chooseSignInBrowser({{"com.google.Chrome", ""}}));    // a record with no app is no browser
}

void oneProfilePerAccount() {
    const std::string home = "/h/.nexus/client";
    CHECK(signInProfileDir(home, "", "personal") == home + "/signin-browser/local/personal");
    CHECK(signInProfileDir(home, "studio.local", "personal") == home + "/signin-browser/studio.local/personal");
    CHECK(signInProfileDir(home, "", "personal") != signInProfileDir(home, "", "claude-main"));
    CHECK(signInProfileDir(home, "glenn@studio:22", "a") == home + "/signin-browser/glenn_studio_22/a");
    // Nothing leaves signin-browser.
    CHECK(signInProfileDir(home, "..", "..") == home + "/signin-browser/_/_");
    CHECK(signInProfileDir(home, "", "../../x") == home + "/signin-browser/local/.._.._x");
    CHECK(signInProfileDir(home, "", "") == home + "/signin-browser/local/_");
}

void commandsPerBrowser() {
    const std::string dir = "/h/p";
    CHECK((signInBrowserCommand(kChrome, dir, kUrl, true) ==
           std::vector<std::string>{"/usr/bin/open", "-n", "-a", "/Applications/Google Chrome.app", "--args",
                                    "--user-data-dir=/h/p", "--no-first-run", "--no-default-browser-check",
                                    "--new-window", kUrl}));
    CHECK((signInBrowserCommand(kFirefox, dir, kUrl, true) ==
           std::vector<std::string>{"/usr/bin/open", "-n", "-a", "/Applications/Firefox.app", "--args", "-profile",
                                    "/h/p", "-new-tab", kUrl}));
    CHECK((signInBrowserCommand({"com.google.Chrome", "/opt/chrome"}, dir, kUrl, false) ==
           std::vector<std::string>{"/opt/chrome", "--user-data-dir=/h/p", "--no-first-run",
                                    "--no-default-browser-check", "--new-window", kUrl}));
}

struct Fake {
    std::vector<BrowserCandidate> browsers;
    std::vector<std::vector<std::string>> spawned;
    std::vector<std::string> fellBack;
    bool spawnWorks = true;
    SignInBrowserDesc desc(const std::string& clientDir) {
        SignInBrowserDesc d;
        d.clientDir = clientDir;
        d.candidates = [this] { return browsers; };
        d.spawn = [this](const std::vector<std::string>& argv) {
            spawned.push_back(argv);
            return spawnWorks;
        };
        d.fallback = [this](const std::string& url) { fellBack.push_back(url); };
        d.macos = true;
        return d;
    }
};

std::string profileOf(const std::vector<std::string>& argv) {
    for (const auto& a : argv)
        if (a.starts_with("--user-data-dir=")) return a.substr(16);
    return {};
}

// The bug of 2026-12-01: every sign-in went to the default browser, whose one claude.ai session was another account's.
// Each account now has a profile of its own, the same one every time, made private (0700).
void eachAccountItsOwnProfile() {
    Scratch s;
    CHECK(!s.dir.empty());
    Fake f;
    f.browsers = {kSafari, kChrome};
    const auto desc = f.desc(s.dir);
    CHECK(openInAccountBrowser(desc, "", "personal", kUrl));
    CHECK(openInAccountBrowser(desc, "", "claude-main", kUrl));
    CHECK(openInAccountBrowser(desc, "", "personal", kUrl));
    CHECK(f.fellBack.empty());
    CHECK(f.spawned.size() == 3);
    if (f.spawned.size() == 3) {
        const auto personal = profileOf(f.spawned[0]), main = profileOf(f.spawned[1]);
        CHECK(personal == s.dir + "/signin-browser/local/personal");
        CHECK(main == s.dir + "/signin-browser/local/claude-main");
        CHECK(profileOf(f.spawned[2]) == personal);
        CHECK(f.spawned[0][3] == kChrome.path && f.spawned[0].back() == kUrl);
        struct stat st{};
        CHECK(::stat(personal.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & 0777) == 0700);
        CHECK(::stat((s.dir + "/signin-browser").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
    }
}

// Safari alone, a browser that does not start, or no client home: the page opens in the default browser as before
// (the server's email check is the guard then), never nowhere.
void fallsBackToTheDefaultBrowser() {
    Scratch s;
    Fake f;
    f.browsers = {kSafari};
    CHECK(!openInAccountBrowser(f.desc(s.dir), "", "personal", kUrl));
    CHECK(f.spawned.empty() && f.fellBack == std::vector<std::string>{kUrl});
    CHECK(!std::filesystem::exists(s.dir + "/signin-browser"));
    Fake g;
    g.browsers = {kChrome};
    g.spawnWorks = false;
    CHECK(!openInAccountBrowser(g.desc(s.dir), "", "personal", kUrl));
    CHECK(g.spawned.size() == 1 && g.fellBack == std::vector<std::string>{kUrl});
    Fake h;
    h.browsers = {kChrome};
    CHECK(!openInAccountBrowser(h.desc(""), "", "personal", kUrl));
    CHECK(h.spawned.empty() && h.fellBack == std::vector<std::string>{kUrl});
}

// Functional: the real spawnDetached starts a fake browser, which writes its arguments to a file and ends; the call
// returns once it started, and a program that does not exist is a failure.
void spawn() {
    Scratch s;
    const std::string browser = s.dir + "/fake-browser", out = s.dir + "/argv";
    {
        std::ofstream script(browser);
        script << "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\n' \"$a\"; done > \"" << out << ".part\"\nmv \""
               << out << ".part\" \"" << out << "\"\n";
    }
    ::chmod(browser.c_str(), 0700);
    Fake f;
    f.browsers = {{"com.google.Chrome", browser}};
    auto desc = f.desc(s.dir);
    desc.spawn = spawnDetached;
    desc.macos = false;
    CHECK(openInAccountBrowser(desc, "studio", "personal", kUrl));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!std::filesystem::exists(out) && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    std::ifstream in(out);
    std::stringstream text;
    text << in.rdbuf();
    CHECK(text.str() == "--user-data-dir=" + s.dir + "/signin-browser/studio/personal\n--no-first-run\n"
                        "--no-default-browser-check\n--new-window\n" + kUrl + "\n");
    CHECK(!spawnDetached({s.dir + "/no-such-browser"}));
    CHECK(!spawnDetached({"relative-browser"}));
    CHECK(!spawnDetached({}));
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "spawn") {
        spawn();
    } else if (argc == 1) {
        choosesABrowserThatKeepsProfiles();
        oneProfilePerAccount();
        commandsPerBrowser();
        eachAccountItsOwnProfile();
        fallsBackToTheDefaultBrowser();
    } else {
        return 2;
    }
    std::printf("signin_browser%s: %s\n", argc == 2 ? "_spawn" : "", failures ? "failed" : "ok");
    return failures ? 1 : 0;
}
