// A browser of its own for each account's sign-in (Glenn, 2026-12-01: "If you aren't aligning the browser to that
// account somehow, then THAT'S A BUG").
//
// A Claude sign-in (and every other provider's) completes in the browser for whichever account that browser is
// already signed in to: the CLI's --email only fills in the login page. The default browser carries one claude.ai
// session for the whole machine, so signing in "personal" while it holds claude-main's session hands the server
// claude-main's login, and the server refuses it (nexus-claude-auth exit 11). So the window opens each account's
// sign-in in a browser profile that belongs to that account alone:
//
//   <client home>/signin-browser/<server>/<account>/
//
// The first sign-in shows the login page (the email filled in); every later one finds that account's session and is
// one click, and it can never be another account's. The profile is a separate browser process with its own cookies:
// a Chromium-family browser (Chrome, Chromium, Edge, Brave, Vivaldi) started with --user-data-dir, or Firefox with
// -profile. Which browser: the default one when it can keep a profile, else the first installed one in kPreferred's
// order. With none (Safari alone on a Mac; Windows for now) the page opens in the default browser as before, and
// the server's check of the email (exit 11) stays the guard; its message says what to do in that browser.
//
// The browsers are found through the system's own records (Launch Services, on macOS), never by walking a home folder,
// and nothing here asks macOS for any permission: no Apple Events, no other app's data, only a
// directory in the client home and a process started.

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

enum class BrowserKind { Chromium, Firefox };

// A browser the system knows: `id` is its bundle identifier, `path` its .app bundle.
struct BrowserCandidate {
    std::string id;
    std::string path;
    bool operator==(const BrowserCandidate&) const = default;
};

// What kind of browser `id` names, when it is one that can keep a separate profile per account. Pure.
std::optional<BrowserKind> browserKind(std::string_view id);

// The browser a sign-in opens in: the first of `candidates` (the default browser first, then the installed ones in
// the system's preference order) that can keep a profile; none when none can. Pure.
std::optional<BrowserCandidate> chooseSignInBrowser(const std::vector<BrowserCandidate>& candidates);

// The profile directory of `account` on the server the window reaches as `server` (empty: this machine), under
// `clientDir`. Characters outside [A-Za-z0-9._-] become '_', and a name that is empty, "." or ".." becomes "_", so the
// path never leaves signin-browser. Pure.
std::string signInProfileDir(const std::string& clientDir, const std::string& server, const std::string& account);

// The command that opens `url` in `browser` with `profileDir`: on macOS through /usr/bin/open -n -a <app> --args (a new
// instance; a browser already running that profile takes the page in its own window and the new one ends); elsewhere
// the program itself. Pure.
std::vector<std::string> signInBrowserCommand(const BrowserCandidate& browser, const std::string& profileDir,
                                              const std::string& url, bool macos);

// The browsers this machine has, the default first: Launch Services on macOS (signin_browser_mac.mm); none on Windows
// (the window opens sign-in through ShellExecute, as before), iOS or Linux (no window).
std::vector<BrowserCandidate> systemBrowserCandidates();

// Starts `argv` detached from this process (its own session, its output to /dev/null) and returns once it is started:
// the browser outlives the window. False when it could not be started. POSIX only; false elsewhere.
bool spawnDetached(const std::vector<std::string>& argv);

struct SignInBrowserDesc {
    std::string clientDir;                                              // where the profiles live
    std::function<std::vector<BrowserCandidate>()> candidates;          // systemBrowserCandidates; a test's fake
    std::function<bool(const std::vector<std::string>&)> spawn;         // spawnDetached; a test's fake
    std::function<void(const std::string& url)> fallback;               // the system's default browser
    bool macos = false;
};

// The sign-in opener: opens `url` in the profile of `account` on `server` (signInProfileDir, made mode 0700), else,
// with no browser that keeps a profile or when it cannot start, through `fallback`; a fallback is said on stderr by
// the account's name, never the URL. Returns whether the account's own profile opened it.
bool openInAccountBrowser(const SignInBrowserDesc& desc, const std::string& server, const std::string& account,
                          const std::string& url);

} // namespace nexus
