// Functional tests of in-app sign-in's processes (docs/secrets.md "Sign-in"): nexus-server's runner
// (src/server/signin_runner.h) starting the FAKE `claude` (fake_claude.cpp) under a pty, its helper
// (nexus-signin-open) handing the URL over, the window's gate (src/signin_gate.h) on loopback, and the replay. The test
// plays the browser, on loopback only. Real processes, sockets and time: functional, never unit. No real `claude`, no
// real login page, no real credential: every value is fake_claude.h's.
//
//   signin_functional <fake claude> <helper> <case>      in the directory the case may write in (its working directory)
//
// Cases:
//   same_machine   the helper hands the URL over; the browser's redirect goes straight to the program's listener
//   printed_url    the program prints its URL instead (it opened a browser by a path of its own): the scanner takes it
//   forwarded      the server on another machine: the gate takes the one callback (a stray request and a wrong state
//                  first, each answered "not found", the program untouched), the runner replays it to the program,
//                  which listens on 127.0.0.1 alone (the replay tries [::1] first, then 127.0.0.1)
//   forwarded_v6   the same, the program listening on [::1] alone
//   enrollment     the external providers hand over a loopback page and complete for the right account and flow
//   enrollment_failure  a failed or cancelled external command cannot complete the flow or supply a Claude token
//   quick_exit     the program exits the moment its token is printed: the runner reads its terminal before closing it
//   group          the program leaves a process of its own running: stopped, or exiting, its whole group is ended
//   declined       the person declines on the page: the program exits 1, and its end is reported
//   api_key        the program prints an API key: the scanner passes it over, and the program's end is reported
//   stopped        the flow ends before any URL: the process is ended, its drain reported, its directory removed
//   unguarded      a wrong request straight to the program's listener ends the login: why the gate refuses them
//   gate_in_use    the gate's port is taken: the gate says so, and takes nothing
//   gate_v6_in_use the gate's port is free on 127.0.0.1 but held on [::1]: the gate fails, and listens on neither
//   late           the flow ends after the browser was sent back: the process, told to end, prints its token in the
//                  grace, and the runner hands it over all the same
//   crashed        a server ended without its runner's end: the next runner ends the program it left (it holds the
//                  lock in .signin) and removes every .signin directory left behind, but none under an account entry
//                  that is not itself a directory (a link)
//
// Each case also checks that the runner's log lines hold no byte of the URL's state, the code or the token, and that
// the program saw none of the test's own API key variables (the fake exits 3 if it did).

#include <atomic>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "fake_claude.h"
#include "leak_scan.h"
#include "server/signin_runner.h"
#include "signin_gate.h"
#include "sync/signin.h"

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

std::string selfProgram;
std::string fakeProgram;
std::string helperProgram;

std::uint64_t nowMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// A port free now on loopback.
std::uint16_t freePort() {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a);
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    close(s);
    return ntohs(a.sin_port);
}

// The browser: one GET to loopback `port`, its answer read until the peer closes; empty when nothing answered within
// 5 s. Tries to connect for up to 5 s (a gate binds on a thread of its own).
std::string browserGet(std::uint16_t port, const std::string& target, std::uint64_t patienceMs = 5000) {
    const std::uint64_t until = nowMs() + patienceMs;
    int s = -1;
    while (nowMs() < until) {
        s = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0) {
            break;
        }
        close(s);
        s = -1;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (s < 0) {
        return std::string();
    }
    const std::string request = "GET " + target + " HTTP/1.1\r\nHost: localhost:" + std::to_string(port) +
        "\r\nUser-Agent: fake-browser\r\n\r\n";
    send(s, request.data(), request.size(), 0);
    std::string out;
    char buf[1024];
    while (nowMs() < until) {
        pollfd p{s, POLLIN, 0};
        if (poll(&p, 1, 100) <= 0) {
            continue;
        }
        const ssize_t n = recv(s, buf, sizeof buf, 0);
        if (n <= 0) {
            break;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    close(s);
    return out;
}

struct Run {
    std::unique_ptr<server::SignInRunner> runner;
    bool gotUrl = false;
    std::uint64_t urlId = 0;
    std::string urlAccount;
    std::string enrolledAccount;
    std::string enrolledProvider;
    std::uint64_t enrolledId = 0;
    int enrollmentCount = 0;
    int enrolledAsCount = 0;        // logins kept under another account than the one the sign-in was started for
    std::string enrolledAsAccount;  // the account the sign-in was started for
    std::string enrolledAsActual;   // the account the login was kept under
    sync::SecretValue url;
    int pastePageCount = 0;
    sync::SecretValue pastePage;
    bool gotToken = false;
    sync::SecretValue token;
    bool exited = false;
    std::string why;
    std::vector<std::string> log;
    std::string accounts;
};

// A runner over the fake as bin/claude-<mode>, in this case's directory, opened; its events land in `r`. Relative
// paths keep the helper's socket's path short, whatever the build tree's is.
void setUp(Run& r, const std::string& mode) {
    r.accounts = "accounts";
    std::error_code ec;
    std::filesystem::remove_all("bin", ec);
    std::filesystem::create_directories("bin");
    std::filesystem::create_symlink(fakeProgram, "bin/claude-" + mode, ec);
    CHECK(!ec);
    std::filesystem::create_directories(r.accounts);
    server::SignInRunner::Options o;
    o.claude = "bin/claude-" + mode;
    o.helper = helperProgram;
    o.accounts = r.accounts;
    o.dir = ".";
    o.home = std::filesystem::current_path().string();
    o.path = "/usr/bin:/bin";
    o.now = nowMs;
    if (mode.rfind("forward", 0) == 0 && mode.find('-') != std::string::npos) {
        o.replayPort = static_cast<std::uint16_t>(std::atoi(mode.c_str() + mode.find('-') + 1));
    }
    server::SignInRunner::Events e;
    e.url = [&r](const std::string& account, std::uint64_t id, const sync::SecretValue& url) {
        r.gotUrl = true;
        r.urlAccount = account;
        r.urlId = id;
        r.url = url;
    };
    e.pastePage = [&r](const std::string&, std::uint64_t, const sync::SecretValue& page) {
        ++r.pastePageCount;
        r.pastePage = page;
    };
    e.enrolled = [&r](const std::string& account, const std::string& provider, std::uint64_t id) {
        ++r.enrollmentCount;
        r.enrolledAccount = account;
        r.enrolledProvider = provider;
        r.enrolledId = id;
    };
    e.enrolledAs = [&r](const std::string& account, const std::string& actual, const std::string& provider,
                        std::uint64_t id) {
        ++r.enrolledAsCount;
        r.enrolledAsAccount = account;
        r.enrolledAsActual = actual;
        r.enrolledProvider = provider;
        r.enrolledId = id;
    };
    e.printed =[&r](const std::string&, const sync::SecretValue& token) {
        r.gotToken = true;
        r.token = token;
    };
    e.exited = [&r](const std::string&, std::uint64_t, const std::string& why) {
        r.exited = true;
        r.why = why;
    };
    e.log = [&r](const std::string& line) { r.log.push_back(line); };
    r.runner = std::make_unique<server::SignInRunner>(std::move(o), std::move(e));
    std::string why;
    CHECK(r.runner->open(&why));
    // Each browser name is one link straight to the helper's resolved file (the one program's executable), never a
    // chain through the build's folders: nexus-claude-auth's macOS sandbox lets its sign-in follow only that.
    for (const char* name : {"open", "xdg-open", "sensible-browser"}) {
        std::error_code lec;
        const std::filesystem::path target = std::filesystem::read_symlink(std::string("signin-bin/") + name, lec);
        CHECK(!lec && target == std::filesystem::canonical(helperProgram));
    }
}

// Serves the runner until `done` or 20 s.
bool pump(Run& r, const std::function<bool()>& done) {
    const std::uint64_t until = nowMs() + 20000;
    while (!done() && nowMs() < until) {
        std::vector<pollfd> fds = r.runner->fds();
        poll(fds.data(), static_cast<nfds_t>(fds.size()), 50);
        r.runner->serve();
    }
    return done();
}

// The runner's log lines hold nothing of the values, and the account's directory keeps no config directory.
void checkClean(const Run& r) {
    const test::LeakScan scans[] = {test::LeakScan(fake_claude::kState), test::LeakScan(fake_claude::kCode),
                                    test::LeakScan(fake_claude::kToken), test::LeakScan(fake_claude::kApiKey)};
    for (const std::string& line : r.log) {
        for (const test::LeakScan& s : scans) {
            const std::string found = s.find(line);
            if (!found.empty()) {
                std::fprintf(stderr, "a log line gives a value away: %s\n", found.c_str());
                ++failures;
            }
        }
    }
    CHECK(!std::filesystem::exists(r.accounts + "/claude-main/.signin"));
}

std::string callback(const std::string& state, const std::string& rest) {
    return "/callback?" + rest + "&state=" + state;
}

// Starts the flow and waits for its URL; true with the URL's target.
bool startAndUrl(Run& r, sync::SignInTarget* target) {
    r.runner->start(7, "claude-main");
    CHECK(r.runner->running("claude-main"));
    const bool got = pump(r, [&] { return r.gotUrl || r.exited; });
    CHECK(got && r.gotUrl);
    CHECK(r.urlId == 7);
    return r.gotUrl && sync::parseSignInUrl("claude", r.url.bytes(), target);
}

void sameMachine(const std::string& mode) {
    Run r;
    setUp(r, mode);
    sync::SignInTarget t;
    CHECK(startAndUrl(r, &t));
    CHECK(t.state == fake_claude::kState);
    CHECK(t.path == "/callback");
    const std::string answer = browserGet(t.port, callback(t.state, std::string("code=") + fake_claude::kCode));
    CHECK(answer.rfind("HTTP/1.1 200", 0) == 0);
    CHECK(pump(r, [&] { return r.gotToken; }));
    CHECK(r.token.bytes() == fake_claude::kToken);
    CHECK(sync::isSubscriptionToken(r.token));
    CHECK(pump(r, [&] { return !r.runner->running("claude-main"); }));
    CHECK(!r.exited);   // a flow that printed its token ends as captured, not as an exit
    checkClean(r);
}

void caseSameMachine() { sameMachine("helper"); }
void casePrintedUrl() { sameMachine("print"); }

// Whether this machine has an IPv6 loopback to listen on.
bool hasIpv6Loopback() {
    const int s = socket(AF_INET6, SOCK_STREAM, 0);
    if (s < 0) {
        return false;
    }
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_addr = in6addr_loopback;
    const bool ok = bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0;
    close(s);
    return ok;
}

// The server on another machine (`mode` forward: the program listens on 127.0.0.1 alone; forward6: on [::1] alone):
// the gate takes the one callback, and the runner replays it to the redirect's localhost, IPv6 loopback first, then
// IPv4, so that it reaches the program whichever it listens on.
void forwarded(const std::string& family) {
    const std::uint16_t listener = freePort();
    const std::string mode = family + "-" + std::to_string(listener);
    Run r;
    setUp(r, mode);
    sync::SignInTarget t;
    CHECK(startAndUrl(r, &t));
    CHECK(t.port != listener);
    std::atomic<int> wakes{0};
    SignInGate gate(t, [&] { ++wakes; });
    sync::SecretValue query;
    // A stray request and a wrong state: each "not found", and nothing taken.
    CHECK(browserGet(t.port, "/favicon.ico").rfind("HTTP/1.1 404", 0) == 0);
    CHECK(browserGet(t.port, callback("fakeWrongStateXq", std::string("code=") + fake_claude::kCode))
              .rfind("HTTP/1.1 404", 0) == 0);
    CHECK(!gate.take(&query));
    CHECK(wakes == 0);
    const std::string answer = browserGet(t.port, callback(t.state, std::string("code=") + fake_claude::kCode));
    CHECK(answer.rfind("HTTP/1.1 200", 0) == 0);
    CHECK(wakes == 1); // the hidden app can service the callback without a render tick
    CHECK(answer.find("Sign-in response received. Return to nexus.") != std::string::npos);
    CHECK(answer.find(fake_claude::kCode) == std::string::npos);
    const std::uint64_t until = nowMs() + 5000;
    bool took = false;
    while (!took && nowMs() < until) {
        took = gate.take(&query);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(took);
    CHECK(sync::queryValue(query.bytes(), "code") == fake_claude::kCode);
    // The gate takes one: a second, right callback finds it closed (given the gate's poll to notice), or taken.
    std::this_thread::sleep_for(std::chrono::milliseconds(2 * SignInGate::kPollMs));
    const std::string again = browserGet(t.port, callback(t.state, std::string("code=") + fake_claude::kCode), 300);
    CHECK(again.empty() || again.rfind("HTTP/1.1 404", 0) == 0);
    sync::SecretValue second;
    CHECK(!gate.take(&second));
    r.runner->replay(r.urlId, "claude-main", t, query);
    query.clear();
    CHECK(pump(r, [&] { return r.gotToken || r.exited; }));
    CHECK(r.gotToken && r.token.bytes() == fake_claude::kToken);
    CHECK(pump(r, [&] { return !r.runner->running("claude-main"); }));
    CHECK(!r.exited);
    for (const std::string& line : r.log) {
        CHECK(line.find("not replayed") == std::string::npos);
    }
    checkClean(r);
}

void caseForwarded() { forwarded("forward"); }

void caseForwardedV6() {
    if (!hasIpv6Loopback()) {
        std::printf("signin_functional forwarded_v6: this machine has no IPv6 loopback; nothing to check\n");
        return;
    }
    forwarded("forward6");
}

// The program prints its token and exits at once: what it printed is read from its terminal before the terminal is
// closed (the runner drains it after it sees the exit), so the token is handed over.
void caseQuickExit() {
    for (int i = 0; i < 5; ++i) {
        Run r;
        setUp(r, "quick");
        sync::SignInTarget t;
        CHECK(startAndUrl(r, &t));
        browserGet(t.port, callback(t.state, std::string("code=") + fake_claude::kCode));
        CHECK(pump(r, [&] { return !r.runner->running("claude-main"); }));
        CHECK(r.gotToken && r.token.bytes() == fake_claude::kToken && !r.exited);
        checkClean(r);
    }
}

// The pid the `group` fake wrote, or -1.
pid_t grandchildPid() {
    FILE* f = std::fopen("bin/grandchild.pid", "r");
    if (f == nullptr) {
        return -1;
    }
    long v = -1;
    if (std::fscanf(f, "%ld", &v) != 1) {
        v = -1;
    }
    std::fclose(f);
    return static_cast<pid_t>(v);
}

// Whether `pid` has ended (and been collected by init) within 5 s.
bool endsSoon(pid_t pid) {
    const std::uint64_t until = nowMs() + 5000;
    while (nowMs() < until) {
        if (kill(pid, 0) != 0 && errno == ESRCH) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

// A program that left a process of its own running (in its group, deaf to the hangup): stopped, its whole group is
// ended; exiting after its token, its group is ended as it is collected. No process of a sign-in outlives it.
void caseGroup() {
    {
        Run r;
        setUp(r, "group");
        sync::SignInTarget t;
        CHECK(startAndUrl(r, &t));
        const pid_t g = grandchildPid();
        CHECK(g > 1 && kill(g, 0) == 0);
        r.runner->stop("claude-main");
        CHECK(pump(r, [&] { return !r.runner->running("claude-main"); }));
        CHECK(g > 1 && endsSoon(g));
        checkClean(r);
    }
    {
        Run r;
        setUp(r, "group");
        sync::SignInTarget t;
        CHECK(startAndUrl(r, &t));
        const pid_t g = grandchildPid();
        CHECK(g > 1 && kill(g, 0) == 0);
        browserGet(t.port, callback(t.state, std::string("code=") + fake_claude::kCode));
        CHECK(pump(r, [&] { return !r.runner->running("claude-main"); }));
        CHECK(r.gotToken && r.token.bytes() == fake_claude::kToken);
        CHECK(g > 1 && endsSoon(g));
        checkClean(r);
    }
}

void caseDeclined() {
    Run r;
    setUp(r, "deny");
    sync::SignInTarget t;
    CHECK(startAndUrl(r, &t));
    browserGet(t.port, callback(t.state, "error=access_denied"));
    CHECK(pump(r, [&] { return r.exited; }));
    CHECK(r.why == "it exited 1");
    CHECK(!r.gotToken);
    checkClean(r);
}

void caseApiKey() {
    Run r;
    setUp(r, "apikey");
    sync::SignInTarget t;
    CHECK(startAndUrl(r, &t));
    browserGet(t.port, callback(t.state, std::string("code=") + fake_claude::kCode));
    // Not a subscription's login: the scanner passes it over, so nothing is printed; the program's end is reported
    // (the flow fails).
    CHECK(pump(r, [&] { return r.exited; }));
    CHECK(!r.gotToken && r.why == "it exited 0");
    checkClean(r);
}

void caseStopped() {
    Run r;
    setUp(r, "silent");
    r.runner->start(7, "claude-main");
    CHECK(r.runner->running("claude-main"));
    CHECK(std::filesystem::exists(r.accounts + "/claude-main/.signin"));
    r.runner->stop("claude-main");
    CHECK(pump(r, [&] { return !r.runner->running("claude-main"); }));
    CHECK(r.exited);    // the stopped process released its lock; the desk can now finish cancellation
    CHECK(!r.gotUrl);
    checkClean(r);
}

// The flow ends (its deadline, say) after the browser was sent back but before the token: the process, told to end,
// prints its token in the grace before the SIGKILL, and the runner still hands it over (the hub stores it late).
void caseLate() {
    Run r;
    setUp(r, "late");
    sync::SignInTarget t;
    CHECK(startAndUrl(r, &t));
    const std::string answer = browserGet(t.port, callback(t.state, std::string("code=") + fake_claude::kCode));
    CHECK(answer.rfind("HTTP/1.1 200", 0) == 0);
    r.runner->stop("claude-main");
    CHECK(pump(r, [&] { return r.gotToken; }));
    CHECK(r.token.bytes() == fake_claude::kToken && sync::isSubscriptionToken(r.token));
    CHECK(pump(r, [&] { return !r.runner->running("claude-main"); }));
    CHECK(!r.exited);
    checkClean(r);
}

void caseUnguarded() {
    Run r;
    setUp(r, "helper");
    sync::SignInTarget t;
    CHECK(startAndUrl(r, &t));
    browserGet(t.port, "/favicon.ico");
    CHECK(pump(r, [&] { return r.exited; }));
    CHECK(r.why == "it exited 5");
    checkClean(r);
}

void caseGateInUse() {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof a;
    CHECK(bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0 && listen(s, 1) == 0);
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    sync::SignInTarget t;
    t.port = ntohs(a.sin_port);
    t.path = "/callback";
    t.state = fake_claude::kState;
    std::atomic<int> wakes{0};
    SignInGate gate(t, [&] { ++wakes; });
    std::string why;
    const std::uint64_t until = nowMs() + 5000;
    bool failed = false;
    while (!failed && nowMs() < until) {
        failed = gate.failed(&why);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(failed);
    CHECK(wakes == 1);
    CHECK(why.find("cannot be received on this machine") != std::string::npos);
    sync::SecretValue query;
    CHECK(!gate.take(&query));
    close(s);
}

// The port free on 127.0.0.1 but held on [::1] by another program: the gate fails, with a plain line, rather than
// listen on 127.0.0.1 alone while a browser that tries ::1 first gives the callback to that program.
void caseGateV6InUse() {
    const int s = socket(AF_INET6, SOCK_STREAM, 0);
    int on = 1;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof on);
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_addr = in6addr_loopback;
    socklen_t len = sizeof a;
    if (s < 0 || bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 || listen(s, 1) != 0) {
        std::printf("signin_functional gate_v6_in_use: this machine has no IPv6 loopback; nothing to check\n");
        if (s >= 0) {
            close(s);
        }
        return;
    }
    getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
    sync::SignInTarget t;
    t.port = ntohs(a.sin6_port);
    t.path = "/callback";
    t.state = fake_claude::kState;
    SignInGate gate(t);
    std::string why;
    const std::uint64_t until = nowMs() + 5000;
    bool failed = false;
    while (!failed && nowMs() < until) {
        failed = gate.failed(&why);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(failed);
    CHECK(why.find("cannot be received on this machine: [::1]") != std::string::npos);
    // Nothing listens on 127.0.0.1 for it either: the gate let go of both.
    std::this_thread::sleep_for(std::chrono::milliseconds(2 * SignInGate::kPollMs));
    CHECK(browserGet(t.port, "/callback", 300).empty());
    close(s);
}

// The pid in a sign-in's .signin/pid, or -1.
pid_t recordedPid(const std::string& configDir) {
    FILE* f = std::fopen((configDir + "/pid").c_str(), "r");
    if (f == nullptr) {
        return -1;
    }
    long v = -1;
    if (std::fscanf(f, "%ld", &v) != 1) {
        v = -1;
    }
    std::fclose(f);
    return static_cast<pid_t>(v);
}

// A server that ended without its runner's end (a crash): a child process starts a sign-in and _exits, leaving its
// program running and its .signin behind. The next runner's open() ends that program and removes the directory; a
// .signin no program holds (another account's) is removed as well; a .signin that is not a directory is left alone.
void caseCrashed() {
    std::error_code ec;
    std::filesystem::remove_all("accounts", ec);
    std::filesystem::create_directories("accounts/claude-odd");
    std::FILE* odd = std::fopen("accounts/claude-odd/.signin", "w");
    CHECK(odd != nullptr);
    if (odd != nullptr) {
        std::fclose(odd);
    }
    // An account entry that is a link to a directory elsewhere (never ours to sweep): its .signin is left alone.
    std::filesystem::remove_all("elsewhere", ec);
    std::filesystem::create_directories("elsewhere/.signin");
    std::filesystem::create_directory_symlink(std::filesystem::absolute("elsewhere"), "accounts/claude-link", ec);
    CHECK(!ec);
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        Run r;
        setUp(r, "silent");
        r.runner->start(7, "claude-main");
        // Wait until the fake program has checked its terminal and written its greeting: on Linux, closing the pty
        // master in _exit() hangs up the slave (hung_up_tty_ioctl -> EIO), so isatty(0) returns 0 if called after.
        std::vector<pollfd> fds = r.runner->fds();
        bool spoke = false;
        const std::uint64_t readyUntil = nowMs() + 5000;
        while (fds.size() >= 2 && !spoke && nowMs() < readyUntil) {
            fds[1].revents = 0;
            if (poll(&fds[1], 1, 50) > 0 && (fds[1].revents & POLLIN) != 0) {
                spoke = true;
            }
        }
        _exit(spoke && r.runner->running("claude-main") && failures == 0 ? 0 : 1);    // no destructor: as a crash leaves it
    }
    CHECK(child > 0);
    int status = 0;
    waitpid(child, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    const pid_t left = recordedPid("accounts/claude-main/.signin");
    CHECK(left > 1);
    CHECK(left > 1 && kill(left, 0) == 0);      // the program outlived its server
    // Another account's, from a crash longer ago: its program gone, nothing holds its lock.
    std::filesystem::create_directories("accounts/claude-other/.signin");
    std::FILE* stale = std::fopen("accounts/claude-other/.signin/lock", "w");
    CHECK(stale != nullptr);
    if (stale != nullptr) {
        std::fclose(stale);
    }

    Run r;
    setUp(r, "silent");                         // open() sweeps first
    bool gone = false;
    const std::uint64_t until = nowMs() + 5000;
    while (left > 1 && !gone && nowMs() < until) {
        gone = kill(left, 0) != 0 && errno == ESRCH;   // ended, and reaped by init
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(gone);
    CHECK(!std::filesystem::exists("accounts/claude-main/.signin"));
    CHECK(!std::filesystem::exists("accounts/claude-other/.signin"));
    CHECK(std::filesystem::is_regular_file("accounts/claude-odd/.signin"));
    CHECK(std::filesystem::is_directory("elsewhere/.signin"));
    int ended = 0;
    int removed = 0;
    for (const std::string& line : r.log) {
        if (line.find("claude-main's sign-in left by an earlier server: its process ended") != std::string::npos) {
            ++ended;
        }
        if (line == "sign-in: claude-other's sign-in left by an earlier server: its directory removed") {
            ++removed;
        }
    }
    CHECK(ended == 1 && removed == 1);
    if (ended != 1 || removed != 1) {
        for (const std::string& line : r.log) {
            std::fprintf(stderr, "  log: %s\n", line.c_str());   // the sweep's lines: account names only
        }
    }
    checkClean(r);
}

// Each test process has its own directory. The marker stands in for the person finishing on the page, so the
// parent can stop the child at exactly the same point at which another run succeeds or fails.
const std::string enrollmentPath = "/nexus-signin/" + std::string(64, 'a');
const std::string kFakeDevicePage = "https://accounts.x.ai/device?user_code=FKWK-0042";

int fakeEnrollment(const std::string& mode, const std::string& marker, const std::string& account) {
    if (std::filesystem::path(marker).filename() != account || std::getenv("ANTHROPIC_API_KEY") ||
        std::getenv("CLAUDE_CODE_OAUTH_TOKEN") || std::getenv("OPENAI_API_KEY")) {
        return 3;
    }
    // A cancel races an otherwise clean exit. Even that exit must never enroll the account.
    if (mode == "cancel" && std::signal(SIGTERM, [](int) { _exit(0); }) == SIG_ERR) {
        return 9;
    }
    const char* socketPath = std::getenv("NEXUS_SIGNIN_SOCKET");
    const char* flow = std::getenv("NEXUS_SIGNIN_FLOW");
    sockaddr_un addr{};
    if (!socketPath || !flow || std::strlen(socketPath) >= sizeof addr.sun_path) {
        return 4;
    }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socketPath, std::strlen(socketPath) + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        return 5;
    }
    // A Claude-shaped fixture on the private pty must never enroll an external account.
    std::puts(fake_claude::kToken);
    std::fflush(stdout);
    const std::string line = std::string(flow) + " http://127.0.0.1:" + std::to_string(freePort()) +
        enrollmentPath + "\n";
    if (write(fd, line.data(), line.size()) != static_cast<ssize_t>(line.size())) {
        return 6;
    }
    close(fd);
    if (mode == "device") {
        // Grok's and Muse's helper: then the vendor's device page with its code, one message on a connection of its own.
        const int page = socket(AF_UNIX, SOCK_STREAM, 0);
        if (page < 0 || connect(page, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
            return 5;
        }
        const std::string said = std::string(flow) + " ?page " + kFakeDevicePage + "\n";
        if (write(page, said.data(), said.size()) != static_cast<ssize_t>(said.size())) {
            return 6;
        }
        close(page);
    }
    const auto deadline = nowMs() + 10000;
    while (!std::filesystem::exists(marker)) {
        if (nowMs() >= deadline) {
            return 7;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return mode == "failure" ? 8 : 0;
}

void enrollment(const std::string& provider, const std::string& mode) {
    Run r;
    setUp(r, "silent");
    const std::string account = provider + "-test";
    const std::filesystem::path marker = std::filesystem::absolute(account);
    std::filesystem::remove(marker);
    const std::uint64_t id = 23;
    r.runner->start(id, account, provider, {selfProgram, "--fake-enrollment", mode, marker.string(),
                                            "--account", account});
    CHECK(pump(r, [&] { return r.gotUrl || r.exited; }));
    CHECK(r.gotUrl && r.urlId == id && r.urlAccount == account);
    const auto& url = r.url.bytes();
    const std::string prefix = "http://127.0.0.1:";
    const auto pathAt = url.find('/', prefix.size());
    CHECK(url.substr(0, prefix.size()) == prefix && pathAt != std::string::npos && url.substr(pathAt) == enrollmentPath);
    CHECK(r.enrollmentCount == 0);
    if (mode == "device") {
        // The vendor's page reaches the desk's pastePage once, for the window on another machine to open.
        CHECK(pump(r, [&] { return r.pastePageCount != 0 || r.exited; }));
        CHECK(r.pastePageCount == 1 && r.pastePage.bytes() == kFakeDevicePage);
    } else {
        CHECK(r.pastePageCount == 0);
    }
    if (mode == "cancel") {
        r.runner->stop(account);
    } else {
        CHECK(std::filesystem::create_directory(marker));
    }
    CHECK(pump(r, [&] { return !r.runner->running(account); }));
    CHECK(!r.gotToken);
    if (mode == "success" || mode == "device") {
        CHECK(r.enrollmentCount == 1 && r.enrolledId == id && r.enrolledProvider == provider &&
              r.enrolledAccount == account && !r.exited);
    } else {
        CHECK(r.enrollmentCount == 0);
        CHECK(r.exited); // cancelled children also report that their credential lock was released
        if (mode == "failure") {
            CHECK(r.why == "it exited 8");
        }
    }
    const test::LeakScan pageKey(std::string(64, 'a'));
    for (const auto& line : r.log) {
        CHECK(!pageKey.in(line) && line.find(prefix) == std::string::npos && line.find("FKWK") == std::string::npos &&
              line.find("x.ai") == std::string::npos);
    }
    CHECK(!std::filesystem::exists(std::filesystem::path(r.accounts) / account / ".signin"));
    checkClean(r);
    std::filesystem::remove(marker);
}

void caseEnrollment() {
    for (const auto* provider : {"codex", "antigravity", "grok", "muse"}) {
        enrollment(provider, "success");
    }
}

// Grok on the server, its window on another machine: the helper hands over its private page, then the vendor's device
// page; the runner hands that page on once (SignInDesk::pastePage), and the CLI finishes once it is approved there.
void caseDevicePage() { enrollment("grok", "device"); }

void caseAccountSpelling() {
    Run r;
    setUp(r, "helper");
    const std::filesystem::path account = std::filesystem::path(r.accounts) / "CaseExample";
    const auto sentinel = account / ".signin" / "original";
    std::filesystem::create_directories(sentinel);
    if (std::filesystem::exists(std::filesystem::path(r.accounts) / "caseexample")) {
        r.runner->start(1, "caseexample");
        CHECK(r.exited && r.why.find("spelling") != std::string::npos);
        CHECK(!r.runner->running("caseexample") && std::filesystem::exists(sentinel));
    }
    std::filesystem::remove_all(account);
}

void caseEnrollmentFailure() {
    // A verified Claude helper can print a setup-token-shaped line but only its verified completion counts.
    for (int code : {0, 11, 12, 13}) {
        Run r;
        setUp(r, "silent");
        r.runner->start(7, "personal", "claude", {"/bin/sh", "-c", "echo " + std::string(fake_claude::kToken) +
                        "; exit " + std::to_string(code)});
        CHECK(pump(r, [&] { return !r.runner->running("personal"); }));
        CHECK(!r.gotToken && r.enrollmentCount == (code == 0 ? 1 : 0) && r.exited == (code != 0));
        if (code == 11) CHECK(r.why.find("no account's here") != std::string::npos);
        if (code == 12) CHECK(r.why.find("confirm the email") != std::string::npos);
        CHECK(r.enrolledAsCount == 0);
        checkClean(r);
    }
    // A login is refused for its email only when that email is no account's here (Glenn, 2026-12-01: "Stop with the
    // silly cross-account shit."), and the refusal names the one that signed in (the helper's signed-in-email line); a
    // line that is not an address by the runner's rules is never shown.
    const std::string named = "You signed in to Claude as other@example.test, and no account here has that email.";
    const std::string unnamed = "Claude signed in with an email that is no account's here (this one is "
                                "work@example.test).";
    const std::string tooLong = std::string(250, 'a') + "@example.test";
    for (const auto& [line, why] : std::vector<std::pair<std::string, std::string>>{
             {"other@example.test\\n", named}, {"", unnamed}, {"other@example.test", unnamed},
             {"other example.test\\n", unnamed}, {"other@exa\\033[2Jmple.test\\n", unnamed},
             {"other@example.test\\nsecond@example.test\\n", unnamed}, {tooLong + "\\n", unnamed},
             {"\\342\\200\\256other@example.test\\n", unnamed}}) {
        Run r;
        setUp(r, "silent");
        const std::string write = line.empty() ? ":" : "printf '" + line + "' > \"$CLAUDE_CONFIG_DIR/signed-in-email\"";
        r.runner->start(8, "personal", "claude", {"/bin/sh", "-c", write + "; exit 11", "sh", "--email",
                                                  "work@example.test"});
        CHECK(pump(r, [&] { return !r.runner->running("personal"); }));
        CHECK(r.exited && r.enrollmentCount == 0);
        if (r.why != why) {
            std::fprintf(stderr, "for the line \"%s\": %s\n", line.c_str(), r.why.c_str());
            CHECK(false);
        }
        CHECK(!std::filesystem::exists(r.accounts + "/personal/.signin"));
        checkClean(r);
    }
    // The person signed in as another account here, and the helper kept the login under it (its signed-in-account
    // line, exit 0): the runner reports that account as the one signed in, never a refusal. A line that is not an
    // account's name by the runner's rules, or names the asked account itself, is not taken: the sign-in is then the
    // asked account's own, as an exit 0 always was.
    for (const auto& [line, actual] : std::vector<std::pair<std::string, std::string>>{
             {"mas\\n", "mas"}, {"work-2.b_c\\n", "work-2.b_c"}, {"", ""}, {"mas", ""}, {"../mas\\n", ""},
             {".mas\\n", ""}, {"mas other\\n", ""}, {"mas\\nother\\n", ""}, {"personal\\n", ""},
             {std::string(65, 'a') + "\\n", ""}}) {
        Run r;
        setUp(r, "silent");
        const std::string write = line.empty() ? ":" :
            "printf '" + line + "' > \"$CLAUDE_CONFIG_DIR/signed-in-account\"; "
            "printf 'other@example.test\\n' > \"$CLAUDE_CONFIG_DIR/signed-in-email\"";
        r.runner->start(9, "personal", "claude", {"/bin/sh", "-c", write + "; exit 0", "sh", "--email",
                                                  "work@example.test"});
        CHECK(pump(r, [&] { return !r.runner->running("personal"); }));
        CHECK(!r.exited);
        if (actual.empty()) {
            if (r.enrollmentCount != 1 || r.enrolledAsCount != 0) {
                std::fprintf(stderr, "for the account line \"%s\": taken as %s\n", line.c_str(), r.enrolledAsActual.c_str());
                CHECK(false);
            }
        } else {
            CHECK(r.enrollmentCount == 0 && r.enrolledAsCount == 1 && r.enrolledId == 9);
            CHECK(r.enrolledAsAccount == "personal" && r.enrolledAsActual == actual && r.enrolledProvider == "claude");
        }
        CHECK(!std::filesystem::exists(r.accounts + "/personal/.signin"));
        checkClean(r);
    }
    enrollment("grok", "failure");
    enrollment("muse", "cancel");
}

void caseGateCancel() {
    for (bool delivered : {false, true}) {
        sync::SignInTarget target{freePort(), "/callback", "fakeCancelState", "localhost"};
        SignInGate gate(target);
        CHECK(browserGet(target.port, "/favicon.ico").rfind("HTTP/1.1 404", 0) == 0);
        if (delivered) {
            CHECK(browserGet(target.port, callback(target.state, "code=fakeCompletedCode"))
                      .rfind("HTTP/1.1 200", 0) == 0);
        }
        sync::SecretValue query;
        CHECK(gate.stopAndTake(&query) == delivered);
        if (delivered) CHECK(sync::queryValue(query.bytes(), "code") == "fakeCompletedCode");
        CHECK(!gate.stopAndTake(&query));
        const auto late = browserGet(target.port, callback(target.state, "code=fakeLateCode"), 300);
        CHECK(late.empty() || late.rfind("HTTP/1.1 410", 0) == 0);
        CHECK(!gate.take(&query));
    }
}

// `claude auth login` on the server, its window on another machine: the program hands its localhost URL to $BROWSER,
// then prints its paste page (an OSC 8 link) and "Paste code here if prompted > ". The runner holds the URL until the
// page is printed, hands on both once, takes the pasted `code#state` and writes it to the program's terminal with echo
// off, so that the code is never written back; the program then signs in.
void caseClaudePastePage() {
    Run r;
    setUp(r, "silent");
    const std::string redirect = "https://claude.com/cai/oauth/authorize?code=true&client_id=FAKE-client&response_type="
        "code&redirect_uri=http%3A%2F%2Flocalhost%3A" + std::to_string(freePort()) + "%2Fcallback&scope=user%3Ainference"
        "&code_challenge=FAKEchallenge&code_challenge_method=S256&state=" + fake_claude::kState;
    const std::string page = "https://claude.ai/oauth/authorize?code=true&client_id=FAKE-client&response_type=code"
        "&redirect_uri=https%3A%2F%2Fplatform.claude.com%2Foauth%2Fcode%2Fcallback&scope=user%3Ainference"
        "&code_challenge=FAKEchallenge&code_challenge_method=S256&state=" + std::string(fake_claude::kState);
    const std::string pasted = std::string(fake_claude::kCode) + "#" + fake_claude::kState;
    // As the real program: the browser first, then the page a moment later, then the prompt; the line it reads must be
    // the code, and its terminal must not echo by then (exit 9 and 10 otherwise).
    const std::string script =
        "\"$BROWSER\" \"$1\"; sleep 0.2; "
        "printf '\\033]8;;%s\\033\\\\\\033[2m%s\\033[0m\\033]8;;\\033\\\\\\r\\n\\r\\n' \"$2\" \"$2\"; "
        "printf 'Paste code here if prompted > '; IFS= read -r line; [ \"$line\" = \"$3\" ] || exit 9; "
        "stty -a | grep -qw -- -echo || exit 10; exit 0";
    const std::uint64_t id = 31;
    r.runner->start(id, "personal", "claude", {"/bin/sh", "-c", script, "sh", redirect, page, pasted});
    // Held: the URL comes only with its page (printed 0.2 s after the browser was given it), in the same serve.
    CHECK(pump(r, [&] { return r.gotUrl || r.exited; }));
    CHECK(r.gotUrl && r.urlId == id && r.url.bytes() == redirect);
    CHECK(r.pastePageCount == 1 && r.pastePage.bytes() == page);
    r.runner->code(id, "personal", sync::SecretValue(pasted));
    CHECK(pump(r, [&] { return !r.runner->running("personal"); }));
    CHECK(!r.exited && r.enrollmentCount == 1 && r.enrolledId == id && r.enrolledProvider == "claude");
    CHECK(r.pastePageCount == 1);
    checkClean(r);
}

// The paste page never comes (a program that prints none): the URL is handed on after the hold all the same, and no
// code is taken, since nothing asked for one.
void caseClaudeNoPastePage() {
    Run r;
    setUp(r, "silent");
    const std::string redirect = "https://claude.com/cai/oauth/authorize?code=true&client_id=FAKE-client&response_type="
        "code&redirect_uri=http%3A%2F%2Flocalhost%3A" + std::to_string(freePort()) + "%2Fcallback&state=" +
        fake_claude::kState;
    const std::string script = "\"$BROWSER\" \"$1\"; IFS= read -r line; exit 9";
    r.runner->start(32, "personal", "claude", {"/bin/sh", "-c", script, "sh", redirect});
    CHECK(pump(r, [&] { return r.gotUrl || r.exited; }));
    CHECK(r.gotUrl && r.url.bytes() == redirect && r.pastePageCount == 0);
    r.runner->code(32, "personal", sync::SecretValue(std::string(fake_claude::kCode) + "#" + fake_claude::kState));
    bool dropped = false;
    for (const std::string& line : r.log) {
        dropped = dropped || line.find("a pasted code, dropped") != std::string::npos;
    }
    CHECK(dropped);
    r.runner->stop("personal");
    CHECK(pump(r, [&] { return !r.runner->running("personal"); }));
    checkClean(r);
}

struct Case {
    const char* name;
    void (*run)();
};

const Case kCases[] = {
    {"same_machine", caseSameMachine}, {"printed_url", casePrintedUrl}, {"forwarded", caseForwarded},
    {"declined", caseDeclined},        {"api_key", caseApiKey},         {"stopped", caseStopped},
    {"unguarded", caseUnguarded},      {"gate_in_use", caseGateInUse},  {"late", caseLate},
    {"gate_v6_in_use", caseGateV6InUse}, {"crashed", caseCrashed}, {"forwarded_v6", caseForwardedV6},
    {"account_spelling", caseAccountSpelling}, {"enrollment", caseEnrollment},    {"enrollment_failure", caseEnrollmentFailure},
    {"quick_exit", caseQuickExit},     {"group", caseGroup}, {"gate_cancel", caseGateCancel},
    {"claude_paste_page", caseClaudePastePage}, {"claude_no_paste_page", caseClaudeNoPastePage},
    {"device_page", caseDevicePage},
};

} // namespace

int main(int argc, char** argv) {
    if (argc == 6 && std::strcmp(argv[1], "--fake-enrollment") == 0 && std::strcmp(argv[4], "--account") == 0) {
        return fakeEnrollment(argv[2], argv[3], argv[5]);
    }
    if (argc != 4) {
        std::fprintf(stderr, "usage: signin_functional <fake claude> <helper> <case>\n");
        return 2;
    }
    selfProgram = std::filesystem::absolute(argv[0]).string();
    fakeProgram = argv[1];
    helperProgram = argv[2];
    // Made-up key variables in this process's environment: the runner must pass none of them to the program.
    setenv("OPENAI_API_KEY", "FAKEnotAnOpenAIKeyForTheChild", 1);
    setenv("ANTHROPIC_API_KEY", "FAKEnotAKeyForTheChild", 1);
    setenv("CLAUDE_CODE_OAUTH_TOKEN", "FAKEnotATokenForTheChild", 1);
    for (const Case& c : kCases) {
        if (std::strcmp(argv[3], c.name) == 0) {
            c.run();
            if (failures != 0) {
                std::fprintf(stderr, "signin_functional %s: %d check(s) failed\n", c.name, failures);
                return 1;
            }
            std::printf("signin_functional %s: ok\n", c.name);
            return 0;
        }
    }
    std::fprintf(stderr, "signin_functional: no case %s\n", argv[3]);
    return 2;
}
