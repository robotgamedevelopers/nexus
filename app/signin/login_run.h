// One sign-in of an account by its vendor's own program, from start to end (v1.0.80: src/server/signin_runner.cpp and
// the helpers it started, drivers/rpc/nexus_rpc/enroll.py and src/server/nexus-claude-auth, in one).
//
// run_login does it all on the thread it is called on, which it holds until the end: it is work for off the engine's
// loop. It settles what a killed run left (login_home.h), makes a stage, starts the vendor's program there on a
// terminal of its own, inside the wall the caller puts around it, and reads what it prints (vendor_login.h). Out go,
// through `says`, the address the window opens, the vendor's device page, and that a code is wanted; in come, through
// the inbox, the code the person pasted, a browser's redirect, and the order to stop. Then the login is taken: moved
// into the account's home (Codex, Grok, Antigravity, Muse), or handed back for the vault (Claude).
//
// Success is what the account's own check says of the login that is there, never what the program printed or that it
// exited 0. The program and its process group are ended before the login is looked at (one that left the group stays in
// the login's wall); the program's terminal is the server's, so that a server that dies takes it along. A login and a
// code are in SecretValues and wiped buffers alone: neither is in an argument, an environment, a log line or a file but
// the vendor's own, which goes with the stage. Nor is an address, but where Claude itself hands its own to the browser it
// would open, as an argument. POSIX.
#pragma once

#include "login_page.h"
#include "secrets.h"
#include "signin.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::signin {

// What reaches a run while it runs, from any thread.
class LoginInbox {
public:
    struct Item {
        enum class Kind : std::uint8_t { Code, Redirect } kind = Kind::Code;
        SecretValue value;      // the code, or the redirect's query
        SignInTarget target;    // where the redirect goes
    };
    LoginInbox();
    ~LoginInbox();
    LoginInbox(const LoginInbox&) = delete;
    LoginInbox& operator=(const LoginInbox&) = delete;

    void code(SecretValue code);
    void redirect(SignInTarget target, SecretValue query);
    void stop();                // the run ends: its program is ended, and nothing it left is taken
    bool stopped() const;
    std::deque<Item> take();
    int wake_fd() const { return wake_[0]; }

private:
    void put(Item item);
    mutable std::mutex mu_;
    std::deque<Item> items_;
    bool stopped_ = false;
    int wake_[2] = {-1, -1};
};

// A program to start: made by the caller's wall. `keep` are descriptors it needs, closed here once it is started.
struct LoginCommand {
    std::vector<std::string> argv;
    std::vector<std::string> env;   // NAME=VALUE, all of it
    std::vector<int> keep;
    LoginCommand() = default;
    ~LoginCommand();
    LoginCommand(const LoginCommand&) = delete;
    LoginCommand& operator=(const LoginCommand&) = delete;
};

struct LoginSaid {
    enum class Kind : std::uint8_t { Url, Page, CodeWanted, Log } kind = Kind::Log;
    SecretValue value;          // Url: what the window opens; Page: the vendor's own page beside it
    std::string line;           // Log: for the server's log, never anything of the login
};

struct LoginEnd {
    enum class Kind : std::uint8_t {
        Ended,          // no login: why
        SignedIn,       // it is in the account's home, whole, and confirmed where the vendor confirms one
        Token,          // `claude setup-token`'s, for the vault
        ClaudeLogin,    // `claude auth login`'s record, for the vault, and whose it is
    } kind = Kind::Ended;
    SecretValue value;
    std::string email;
    std::string why;
    std::string account{};      // ClaudeLogin, once it is in the vault: the account it was kept for
};

struct LoginJob {
    enum class How : std::uint8_t { Vendor, ClaudeToken, ClaudeVerified } how = How::Vendor;
    enum class Step : std::uint8_t { SignIn, Confirm };
    std::string provider;
    std::string account;        // whose sign-in it is (LoginHome::Env::account)
    bool device = false;        // the vendor's device flow (always for Grok and Muse; Codex's --device-auth)
    std::string home;           // the account's home; the run's own directory lies beside it (LoginHome::beside)
    PageWords words;
    std::uint64_t deadline_ms = kSignInDeadlineMs + kSignInExchangeGraceMs;    // the desk ends a flow before this does
    std::uint64_t kill_grace_ms = 2000;
    // The vendor's command for a step, walled to `stage`. `terminal`: the path of its terminal; empty: it has pipes.
    std::function<bool(Step step, const std::string& stage, const std::string& terminal, LoginCommand& out,
                       std::string* why)> command;
    std::function<int(std::string_view raw)> accept;    // LoginHome::Env::accept
    std::function<void(LoginSaid said)> says;
    std::shared_ptr<LoginInbox> inbox;
};

LoginEnd run_login(const LoginJob& job);
// The directory a sign-in into `home` is made in, beside it.
std::string login_directory(const std::string& home);
// Whether a run that was killed left a login beside `home` that may still land there.
bool login_pending(const std::string& home);
// Settles what a killed run left beside the home `home` (a server's start): a login that had only to be moved is moved,
// and nothing else of them stays.
// `account`: whose home it is; what a run of another's left is given up.
void sweep_login(const std::string& home, const std::string& provider, const std::string& account);

}  // namespace nexus::app::signin
