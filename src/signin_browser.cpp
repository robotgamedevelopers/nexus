#include "signin_browser.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace nexus {
namespace {

struct Known {
    std::string_view id;
    BrowserKind kind;
};

// Each browser that keeps a profile per directory, in the order a sign-in prefers them when the default browser
// cannot (macOS bundle identifiers). Arc and Opera are Chromium underneath but are not here:
// neither is known to honour --user-data-dir.
constexpr Known kPreferred[] = {
    {"com.google.Chrome", BrowserKind::Chromium},
    {"com.microsoft.edgemac", BrowserKind::Chromium},
    {"com.brave.Browser", BrowserKind::Chromium},
    {"org.chromium.Chromium", BrowserKind::Chromium},
    {"com.vivaldi.Vivaldi", BrowserKind::Chromium},
    {"org.mozilla.firefox", BrowserKind::Firefox},
};

std::string component(const std::string& name) {
    std::string out;
    for (const char c : name) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                           c == '_' || c == '-';
        out.push_back(plain ? c : '_');
    }
    if (out.empty() || out == "." || out == "..") return "_";
    return out;
}

} // namespace

std::optional<BrowserKind> browserKind(std::string_view id) {
    for (const Known& k : kPreferred) {
        if (k.id == id) return k.kind;
    }
    return std::nullopt;
}

std::optional<BrowserCandidate> chooseSignInBrowser(const std::vector<BrowserCandidate>& candidates) {
    for (const BrowserCandidate& c : candidates) {
        if (!c.path.empty() && browserKind(c.id)) return c;
    }
    return std::nullopt;
}

std::string signInProfileDir(const std::string& clientDir, const std::string& server, const std::string& account) {
    return clientDir + "/signin-browser/" + component(server.empty() ? "local" : server) + "/" + component(account);
}

std::vector<std::string> signInBrowserCommand(const BrowserCandidate& browser, const std::string& profileDir,
                                              const std::string& url, bool macos) {
    std::vector<std::string> argv;
    if (macos) {
        argv = {"/usr/bin/open", "-n", "-a", browser.path, "--args"};
    } else {
        argv = {browser.path};
    }
    if (browserKind(browser.id) == BrowserKind::Firefox) {
        // No -no-remote: a second sign-in while this profile's window is open goes to that window (Firefox's remote
        // service is per profile), rather than an "already running" error.
        argv.insert(argv.end(), {"-profile", profileDir, "-new-tab", url});
    } else {
        argv.insert(argv.end(), {"--user-data-dir=" + profileDir, "--no-first-run", "--no-default-browser-check",
                                 "--new-window", url});
    }
    return argv;
}

#if !defined(__APPLE__)
// The window runs on macOS and Windows (CMakeLists.txt NEXUS_WINDOW); on Windows a sign-in opens through ShellExecute
// in the default browser as before (url_opener.cpp), and Linux has no window.
std::vector<BrowserCandidate> systemBrowserCandidates() {
    return {};
}
#endif

bool spawnDetached(const std::vector<std::string>& argv) {
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    (void)argv;
    return false;
#else
    if (argv.empty() || argv.front().empty() || argv.front().front() != '/') return false;
    // Everything the children use is made before fork: after it they call only async-signal-safe functions.
    std::vector<char*> args;
    args.reserve(argv.size() + 1);
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    int ready[2];
    if (::pipe(ready) != 0) return false;
    ::fcntl(ready[1], F_SETFD, FD_CLOEXEC);
    const pid_t first = ::fork();
    if (first < 0) {
        ::close(ready[0]);
        ::close(ready[1]);
        return false;
    }
    if (first == 0) {
        // The first child starts a session of its own and the browser in it, then ends: the browser is reparented,
        // never this process's child, so it leaves no zombie however long it runs.
        ::close(ready[0]);
        ::setsid();
        const pid_t second = ::fork();
        if (second < 0) ::_exit(1);
        if (second == 0) {
            const int null = ::open("/dev/null", O_RDWR);
            if (null >= 0) {
                ::dup2(null, 0);
                ::dup2(null, 1);
                ::dup2(null, 2);
            }
            ::execv(args[0], args.data());
            const char failed = 1;
            (void)!::write(ready[1], &failed, 1);
            ::_exit(127);
        }
        ::_exit(0);
    }
    ::close(ready[1]);
    int status = 0;
    while (::waitpid(first, &status, 0) < 0 && errno == EINTR) {
    }
    // The pipe closes at exec (FD_CLOEXEC) with nothing written, or carries one byte when exec failed.
    char failed = 0;
    ssize_t n;
    while ((n = ::read(ready[0], &failed, 1)) < 0 && errno == EINTR) {
    }
    ::close(ready[0]);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 && n == 0;
#endif
}

bool openInAccountBrowser(const SignInBrowserDesc& desc, const std::string& server, const std::string& account,
                          const std::string& url) {
    const auto fallback = [&](const char* why) {
        std::fprintf(stderr, "nexus: %s's sign-in opened in the default browser: %s\n", component(account).c_str(),
                     why);
        if (desc.fallback) desc.fallback(url);
        return false;
    };
    if (desc.clientDir.empty()) return fallback("the window has no home directory for its sign-in browsers");
    const auto browser = desc.candidates ? chooseSignInBrowser(desc.candidates()) : std::nullopt;
    if (!browser) {
        return fallback("no browser here keeps a profile per account (Chrome, Edge, Brave, Chromium, Vivaldi or "
                        "Firefox); check that the browser is signed in to the account being signed in");
    }
    const std::string dir = signInProfileDir(desc.clientDir, server, account);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) return fallback("its profile directory could not be made");
#if !defined(_WIN32)
    for (auto at = std::filesystem::path(dir); at.string().size() > desc.clientDir.size(); at = at.parent_path()) {
        ::chmod(at.c_str(), 0700);
    }
#endif
    if (!desc.spawn || !desc.spawn(signInBrowserCommand(*browser, dir, url, desc.macos)))
        return fallback("its browser did not start");
    return true;
}

} // namespace nexus
