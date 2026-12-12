// Functional tests of the link, end to end: nexus-server started over real ssh to this machine by the window's own
// bootstrap, and headless windows (the window's model and mirror, without drawing) talking to it over real UDP through
// mosh's transport. Each run has a server of its own, in the directory <dir> it is given (its socket and log), and
// stops it at the end. A run stops any server an earlier run left in <dir> first, and the `stop` form (the tests'
// cleanup fixture, which ctest runs even after a crash or a timeout) stops the servers in every directory it names, so
// no server outlives the tests. The session key is never printed.
//
//   link_e2e <nexus-server> <dir> roundtrip <host> <nexus-fake-driver>
//       the window's own link thread (link/client.h) through ssh <host>: a prompt sent to one AI comes back with
//       its reply from the AI's driver (the fake, named in <dir>/drivers), one queued to another shows queued;
//       then a window that states no state format (one from before formats) is refused in the one line that says to
//       update nexus, and stops trying;
//       then the link shuts down and the server ends the session
//   link_e2e <nexus-server> <dir> outage
//       through a relay on loopback that the test can cut: prompts sent while the network is down for 8 s arrive once
//       each when it comes back, the window says it has no contact while it is down, and converges after
//   link_e2e <nexus-server> <dir> soak <clients> <prompts>
//       several windows at once, prompts from each to random AIs: every window ends holding the server's state,
//       each prompt applied once, each window's prompts in its order, and every window's transcripts agree
//   link_e2e <nexus-server> <dir> restart
//       the server started by the test and killed with SIGKILL while a window is connected, then started again: a new
//       session of the same window (its client id) finds every session and queue there, sends all its actions again
//       under the same numbers, and only the new one is applied; a session that would skip actions is refused
//   link_e2e <nexus-server> <dir> flush <nexus-fake-driver>
//       the server started by the test with its store's flush gated (server/flush_gate.h): a batch held between its
//       write and its flush tells the driver nothing, shows the window nothing and acknowledges nothing; lost there (the
//       server killed), the restarted server holds what was durable, and the window's action sent again is applied
//       and sent to the driver once
//   link_e2e <nexus-server> <dir> secret <nexus-fake-driver>
//       the server started by the test under a HOME of its own in <dir>: ada's driver asks for a1's login, the window
//       answers the request it sees with a fake value over the real link, the value lands in its file (0600) and,
//       the server stopped, no run, hex, base64 or length of it is in any other file the run left (server.log with
//       the server's and the driver's standard error, the driver's environment, the store) or the window's state
//   link_e2e <nexus-server> <dir> AIs <nexus-fake-driver>
//       a fresh server under a HOME of its own in <dir> with one AI, ada, on the fake driver: a window that knows no
//       AI shows ada's tab alone, from the server's list, and a prompt typed there starts ada's session and comes
//       back answered; an AI added to ais.json and reloaded appears in the open window, and goes once taken out
//   link_e2e <nexus-server> <dir> signin <fake claude> [leaky]
//       in-app sign-in through the real server with the FAKE claude and two windows: which link gets the URL, the
//       flow let go of when its window's link ends and taken over by the other, the forwarded callback replayed, the
//       token in a1's file, `config sign-in`, and every file and the other window's states searched for the values;
//       `leaky`, with nexus-server-leaky: the search must find the leak that build writes to server.log
//   link_e2e <nexus-server> <dir> helper-signin <python> <fixture> <codex|grok|muse|antigravity> <fake vendor>
//       an account of that harness signed in through the real server, link and sign-in helper (enroll.py), with only
//       the vendor's CLI fake (fake_vendor.cpp): on the helper's local page (codex, grok, muse), approved once the page
//       offers the vendor's link, or by a code pasted in the window (antigravity); the login only in the account's
//       harness home, `config sign-in`, a fresh server taking it with no flow, and /logout removing it
//   link_e2e <nexus-server> <dir> takeover
//       the window's own link thread connected to a server the test started; the server stops cleanly (ending its link
//       session), a stopped server stays stopped across reconnect attempts while an action is queued, and once the
//       test starts the next server (as the service does) the window reconnects by itself, applies the queued action
//       and a live one once each, and prints the time to live state in ms; then the server is killed (no shutdown
//       reaches the window) and started again, and the window finds it lost by its silence and reconnects the same way
//   link_e2e <nexus-server> stop <dir>...
//       stops the server in each directory, if one runs, and removes the directory

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>

#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "fake_mosh.h"
#include "accounts/registry.h"
#include "command.h"
#include "leak_scan.h"
#include "link/bootstrap.h"
#include "link/client.h"
#include "link/mosh_link.h"
#include "model.h"
#include "sync/client.h"
#include "sync/ai_strip.h"
#include "sync/hub.h"
#include "server/build_manifest.h"
#include "server/builds.h"
#include "server/install.h"
#include "server/sha256.h"
#include "sync/mirror.h"
#include "sync/ui_bundle.h"

extern char** environ;

namespace {

using namespace nexus;
using Clock = std::chrono::steady_clock;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

const std::vector<AIInfo> kAIs = {{"ada", "m1"}, {"bo", "m2"}, {"cy", "m3"}};

// Each window first sends an ensure for every AI, in the AIs' order, as the app does: the server makes a
// session for each AI that has none, minting ids from 1, so on a fresh server ada's is 1, bo's 2 and cy's 3,
// whichever window's ensure arrives first (each window's arrive in order). The runs check it against the state.
sync::SessionId sid(const std::string& name) {
    for (std::size_t i = 0; i < kAIs.size(); ++i) {
        if (kAIs[i].name == name) {
            return i + 1;
        }
    }
    std::fprintf(stderr, "link_e2e: no AI %s\n", name.c_str());
    std::exit(1);
}

sync::Action act(sync::ActionKind kind, sync::SessionId session, std::string text) {
    sync::Action a;
    a.kind = kind;
    a.session = session;
    a.text = std::move(text);
    return a;
}

std::vector<sync::Action> ensures() {
    std::vector<sync::Action> out;
    for (const AIInfo& f : kAIs) {
        sync::Action a;
        a.kind = sync::ActionKind::Ensure;
        a.aiName = f.name;
        out.push_back(a);
    }
    return out;
}

// Whether the state holds each AI's session at the id sid() gives it, and no other.
bool sessionsAsMinted(const sync::Sessions& state) {
    for (const AIInfo& f : kAIs) {
        const sync::SessionView* v = state.first(f.name);
        if (v == nullptr || v->id != sid(f.name)) {
            return false;
        }
    }
    return state.sessions().size() == kAIs.size();
}

// Stops the server in `dir`, if one runs there, and removes `dir`, with the server's log printed first when there is
// one. No socket, or a socket no server answers on (left by a server that was killed), is nothing to stop. False only
// when a server answered and did not stop.
bool stopIn(const std::string& binary, const std::string& dir) {
    bool ok = true;
    if (access((dir + "/server.sock").c_str(), F_OK) == 0) {
        Command c{binary, {"stop", "--dir", dir}, binary + " stop --dir " + dir};
        const CommandResult r = runCommand(c, 10);
        const bool stopped = r.end == CommandResult::End::Exited && r.code == 0;
        ok = stopped || r.err.find("no server answers") != std::string::npos;
        if (!stopped)
            std::fprintf(stderr, "link_e2e: stopping the server in %s: %s\n", dir.c_str(), r.err.c_str());
    }
    if (access((dir + "/server.log").c_str(), R_OK) == 0) {
        Command cat{"/bin/cat", {dir + "/server.log"}, "cat"};
        std::printf("--- server log, %s ---\n%s------------------\n", dir.c_str(), runCommand(cat, 5).out.c_str());
    }
    // A placed build's files and folders are read-only (server/builds.h): made writable first, so rm can remove them.
    if (access(dir.c_str(), F_OK) == 0) {
        Command writable{"/bin/chmod", {"-R", "u+w", dir}, "chmod"};
        runCommand(writable, 5);
    }
    Command rm{"/bin/rm", {"-rf", dir}, "rm"};
    runCommand(rm, 5);
    return ok;
}

// The server of this run, in `dir`: whatever an earlier run left there is stopped first, and this run's server is
// stopped (and `dir` removed) at the end.
struct Server {
    std::string binary;
    std::string dir;
    Server(std::string b, std::string d) : binary(std::move(b)), dir(std::move(d)) {
        if (!stopIn(binary, dir))
            std::exit(1);
    }
    ~Server() { stopIn(binary, dir); }
    link::Bootstrap bootstrap(const std::string& host) const {
        link::Bootstrap b;
        b.host = host;
        // CI on a fleet Linux runner reaches this machine through an sshd of the job's own (.github/ssh-localhost.sh),
        // whose ssh wrapper NEXUS_E2E_SSH names; elsewhere the link's own ssh, as the product runs it.
        if (const char* ssh = std::getenv("NEXUS_E2E_SSH"); ssh != nullptr && *ssh != '\0')
            b.ssh = ssh;
        // Its HOME is the test's own, under `dir`, so no run reads or writes the machine's ~/.nexus.
        b.command = {"/usr/bin/env", "HOME=" + dir + "/home", binary, "new", "--dir", dir};
        return b;
    }
};

// These tests check what the link does, never how fast this machine is. A wait for the link to get somewhere ends when
// its condition holds, and fails only when nothing has moved for kStallSeconds. Every action the server applies is
// durable before it is acknowledged: each pass of its loop writes the pass's actions in one write and makes them
// durable in one F_FULLFSYNC (fsync off macOS; server/server.cpp, store/journal.cpp), and that flush waits on every
// other writer to the drive, so on a loaded machine one pass can take seconds where it takes milliseconds alone. A
// fixed deadline on a whole wait measures the machine; a run that is still making progress is not cut. A link that
// hangs, or loses an action, makes no progress and still fails, kStallSeconds after its last step. kStallSeconds is
// the bound the link gives one step of its own: the bootstrap's ssh (link::Bootstrap::timeoutSeconds).
constexpr int kStallSeconds = 30;

// Calls step() until done() holds, or until progress() has not changed for kStallSeconds.
bool whileProgressing(const std::function<bool()>& done, const std::function<std::uint64_t()>& progress,
                      const std::function<void()>& step) {
    std::uint64_t last = progress();
    auto moved = Clock::now();
    while (!done()) {
        step();
        const std::uint64_t now = progress();
        if (now != last) {
            last = now;
            moved = Clock::now();
        } else if (Clock::now() - moved > std::chrono::seconds(kStallSeconds)) {
            return done();
        }
    }
    return true;
}

// One step with nothing to watch but the clock (a server starting, a link connecting): up to `seconds`.
bool waitFor(const std::function<bool()>& done, int seconds) {
    const auto deadline = Clock::now() + std::chrono::seconds(seconds);
    while (Clock::now() < deadline) {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return done();
}

std::size_t tabOf(const Model& m, const std::string& name) {
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        if (m.tab(i).name == name)
            return i;
    }
    std::fprintf(stderr, "link_e2e: no tab %s\n", name.c_str());
    std::exit(1);
}

double seconds(Clock::time_point since) {
    return std::chrono::duration<double>(Clock::now() - since).count();
}

// A session with no driver: the server's notice for a prompt it could not send (server/driver_table.h), which the runs
// other than roundtrip get, having no drivers file.
bool noDriver(const std::string& text) {
    return text.find(" has no driver, so the prompt was not sent") != std::string::npos;
}

bool writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path);
    out << text;
    return static_cast<bool>(out.flush());
}

// The directory an AI works in, made: `dir`/work, beside the test's HOME (`dir`/home), never `dir`, which holds that
// HOME (no AI but the admin works in the home directory or a folder holding it, policy::workDirRefusal).
std::string aiDir(const std::string& dir) {
    const std::string work = dir + "/work";
    std::filesystem::create_directories(work);
    return work;
}

// ---- roundtrip: the window's own link thread ----

int roundtrip(const std::string& binary, const std::string& dir, const std::string& host, const std::string& fake) {
    Server server(binary, dir);
    // ada's driver is the fake, answering one prompt; the server reads the drivers file at the prompt.
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string reply = "send\nemit {\"kind\":\"session\",\"id\":\"s-1\"}\n"
        "emit {\"kind\":\"text\",\"delta\":\"hello \"}\n"
        "emit {\"kind\":\"text\",\"delta\":\"back\"}\nemit {\"kind\":\"text-end\"}\n"
        "emit {\"kind\":\"tool\",\"name\":\"Read\",\"summary\":\"a file\"}\n"
        "emit {\"kind\":\"done\",\"outcome\":\"ok\"}\n";
    CHECK(writeFile(dir + "/ada.script", "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"fake\",\"features\":[\"limit\"]}\n"
        "emit {\"kind\":\"credential\",\"billing\":\"subscription\",\"plan\":\"max\"}\n" + reply + reply));
    CHECK(writeFile(dir + "/drivers", "driver fake " + fake + " --script " + dir + "/ada.script\nai ada fake " + aiDir(dir) +
        "\n"));
    // A window of this build.
    {
        Model model(kAIs, {"sprint"});
        sync::Mirror mirror;
        const auto start = Clock::now();
        link::ClientLink::Options options;
        options.bootstrap = server.bootstrap(host);
        link::ClientLink link(options);
        link::ClientLink::Snapshot s;
        auto pump = [&] {
            if (link.poll(&s))
                mirror.apply(model, s.sessions);
        };
        // Until the link gets somewhere: the server's next state, or its acknowledging everything sent.
        auto until = [&](const std::function<bool()>& done) {
            return whileProgressing([&] { pump(); return done(); },
                [&] { return s.stateNum * 2 + (s.acknowledged ? 1 : 0); },
                [] { std::this_thread::sleep_for(std::chrono::milliseconds(10)); });
        };
        // The link ends Connecting by itself, connected or failed, within its own bounds: ssh -G (10 s), then the
        // bootstrap's ssh (timeoutSeconds). The wait is those, and one stall more.
        CHECK(waitFor([&] { pump(); return s.phase != sync::LinkPhase::Connecting; },
            10 + options.bootstrap.timeoutSeconds + kStallSeconds));
        if (s.phase == sync::LinkPhase::Failed)
            std::fprintf(stderr, "link_e2e: %s\n", s.problem.c_str());
        CHECK(s.phase == sync::LinkPhase::Connected);
        std::printf("this build's window connected to %s in %.2f s\n", host.c_str(),
            seconds(start));
        const auto sent = Clock::now();
        for (const sync::Action& a : ensures()) {
            link.send(a);
        }
        link.send(act(sync::ActionKind::Send, sid("ada"), "hello over mosh"));
        link.send(act(sync::ActionKind::Queue, sid("bo"), "for later"));
        const std::size_t ada = tabOf(model, "ada");
        const std::size_t bo = tabOf(model, "bo");
        const std::size_t want = 3;
        CHECK(until([&] { return model.tab(ada).transcript.size() == want && model.tab(bo).queue.size() == 1; }));
        std::printf("round trip in %.3f s\n", seconds(sent));
        const std::vector<Entry>& t = model.tab(ada).transcript;
        CHECK(t.size() == want);
        if (t.size() == want) {
            CHECK(t[want - 3].kind == EntryKind::Person);
            CHECK(t[want - 3].text == "hello over mosh");
            CHECK(t[want - 2].kind == EntryKind::AI && t[want - 2].text == "hello back");
            CHECK(t[want - 1].kind == EntryKind::Tool);
            CHECK(t[want - 1].text == "Read: a file");
        }
        // The AI is idle once its turn ends.
        const std::size_t adaId = model.tab(ada).id;
        CHECK(until([&] { const sync::Activity* a = mirror.activity(adaId); return a != nullptr &&
            *a == sync::Activity::Idle; }));
        CHECK(model.tab(bo).queue == std::vector<std::string>{"for later"});
        CHECK(model.tab(bo).transcript.empty());
        CHECK(until([&] { return s.acknowledged && s.sent == 5u; }));
        CHECK(sessionsAsMinted(s.sessions));
    }   // the link shuts down at the end of its block
    // A window from before formats (it states none: format 1, below the server's floor of 6) is refused at once, in
    // the one plain line that says to update nexus, and stops trying: only a new window can link (2026-12-01).
    {
        link::ClientLink::Options options;
        options.bootstrap = server.bootstrap(host);
        options.bootstrap.stateFormat = 0;
        link::ClientLink link(options);
        link::ClientLink::Snapshot s;
        CHECK(waitFor([&] { link.poll(&s); return s.phase == sync::LinkPhase::Failed && s.refused; },
            10 + options.bootstrap.timeoutSeconds + kStallSeconds));
        CHECK(s.problem.find("This window is too old for nexus-server") == 0);
        CHECK(s.problem.find("update nexus.") != std::string::npos && s.problem.find('\n') == std::string::npos);
        std::printf("an older window refused: %s\n", s.problem.c_str());
    }
    // Each session's UDP was bound on the address the window sent to, never on every interface: loopback for
    // localhost.
    std::ifstream logFile(dir + "/server.log");
    const std::string log((std::istreambuf_iterator<char>(logFile)), std::istreambuf_iterator<char>());
    auto count = [&](const std::string& part) {
        std::size_t n = 0;
        for (std::size_t at = log.find(part); at != std::string::npos; at = log.find(part, at + 1)) ++n;
        return n;
    };
    CHECK(count(" on UDP port ") == 1);    // the refused window made no session
    CHECK(log.find(" at ::,") == std::string::npos && log.find(" at 0.0.0.0,") == std::string::npos);
    if (host == "localhost")
        CHECK(count(" at 127.0.0.1, ") == 1);
    std::printf("roundtrip through %s: %s\n", host.c_str(), failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}

// ---- the relay the outage cuts ----

class Relay {
public:
    Relay(const std::string& serverPort) {
        front_ = socket(AF_INET, SOCK_DGRAM, 0);
        back_ = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(front_, reinterpret_cast<sockaddr*>(&a), sizeof a);
        socklen_t len = sizeof a;
        getsockname(front_, reinterpret_cast<sockaddr*>(&a), &len);
        port_ = std::to_string(ntohs(a.sin_port));
        server_.sin_family = AF_INET;
        server_.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        server_.sin_port = htons(static_cast<std::uint16_t>(std::stoi(serverPort)));
        fcntl(front_, F_SETFL, O_NONBLOCK);
        fcntl(back_, F_SETFL, O_NONBLOCK);
    }
    ~Relay() {
        close(front_);
        close(back_);
    }
    const std::string& port() const { return port_; }
    std::vector<int> fds() const { return {front_, back_}; }
    bool down = false;
    std::size_t dropped = 0;
    // Moves every datagram waiting, either way, unless the network is down.
    void pump() {
        char buf[2048];
        for (;;) {
            sockaddr_in from{};
            socklen_t len = sizeof from;
            const ssize_t n = recvfrom(front_, buf, sizeof buf, 0, reinterpret_cast<sockaddr*>(&from), &len);
            if (n < 0)
                break;
            client_ = from;
            haveClient_ = true;
            if (down)
                ++dropped;
            else
                sendto(back_, buf, static_cast<std::size_t>(n), 0, reinterpret_cast<const sockaddr*>(&server_),
                    sizeof server_);
        }
        for (;;) {
            const ssize_t n = recv(back_, buf, sizeof buf, 0);
            if (n < 0)
                break;
            if (down || !haveClient_)
                ++dropped;
            else
                sendto(front_, buf, static_cast<std::size_t>(n), 0, reinterpret_cast<const sockaddr*>(&client_),
                    sizeof client_);
        }
    }

private:
    int front_ = -1;
    int back_ = -1;
    std::string port_;
    sockaddr_in server_{};
    sockaddr_in client_{};
    bool haveClient_ = false;
};

// One headless window over a ClientSession of its own, driven by the test's loop.
struct Window {
    std::unique_ptr<link::ClientSession> session;
    Model model{kAIs, {"sprint"}};
    sync::Mirror mirror;
    std::uint64_t mirroredNum = ~std::uint64_t(0);
    void after() {
        if (session->stateNum() != mirroredNum) {
            mirroredNum = session->stateNum();
            mirror.apply(model, session->state());
        }
    }
};

// One round for every window (and the relay): tick, poll for up to `ms`, read.
void step(std::vector<Window*>& windows, Relay* relay, int ms) {
    link::freezeClock();
    std::string why;
    std::vector<pollfd> fds;
    std::vector<int> owner;
    int wait = ms;
    for (std::size_t w = 0; w < windows.size(); ++w) {
        windows[w]->session->tick(&why);
        wait = std::min(wait, std::max(0, windows[w]->session->waitMs()));
        for (int fd : windows[w]->session->fds()) {
            fds.push_back(pollfd{fd, POLLIN, 0});
            owner.push_back(static_cast<int>(w));
        }
    }
    if (relay != nullptr) {
        for (int fd : relay->fds()) {
            fds.push_back(pollfd{fd, POLLIN, 0});
            owner.push_back(-1);
        }
    }
    ::poll(fds.data(), static_cast<nfds_t>(fds.size()), wait);
    link::freezeClock();
    if (relay != nullptr)
        relay->pump();
    for (std::size_t k = 0; k < fds.size(); ++k) {
        if (owner[k] >= 0 && (fds[k].revents & POLLIN))
            windows[static_cast<std::size_t>(owner[k])]->session->receive(&why);
    }
    for (Window* w : windows)
        w->after();
}

bool openWindow(const Server& server, const std::string& host, const std::string& ip, const Relay* relayFor,
                Window* w, link::Connect* connect) {
    std::string why;
    if (!link::bootstrap(server.bootstrap(host), runCommand, connect, &why)) {
        std::fprintf(stderr, "link_e2e: %s\n", why.c_str());
        return false;
    }
    w->session = std::make_unique<link::ClientSession>(connect->key, ip, relayFor ? relayFor->port() : connect->port);
    return true;
}

// ---- outage ----

int outage(const std::string& binary, const std::string& dir) {
    Server server(binary, dir);
    link::Connect connect;
    std::string why;
    if (!link::bootstrap(server.bootstrap("localhost"), runCommand, &connect, &why)) {
        std::fprintf(stderr, "link_e2e: %s\n", why.c_str());
        return 1;
    }
    Relay relay(connect.port);
    Window w;
    w.session = std::make_unique<link::ClientSession>(connect.key, "127.0.0.1", relay.port());
    std::vector<Window*> windows{&w};
    const std::size_t ada = tabOf(w.model, "ada");
    auto settle = [&](const std::function<bool()>& done) {
        return whileProgressing(done, [&] { return w.session->stateNum() * 2 + (w.session->allAcknowledged() ? 1 : 0); },
            [&] { step(windows, &relay, 50); });
    };
    CHECK(settle([&] { return w.session->stateNum() > 0; }));
    for (const sync::Action& a : ensures()) {
        w.session->add(a);
    }
    w.session->add(act(sync::ActionKind::Send, sid("ada"), "before"));
    CHECK(settle([&] { return w.model.tab(ada).transcript.size() == 2 && w.session->allAcknowledged(); }));

    // The network goes down for 8 s; three prompts are sent during it.
    relay.down = true;
    const auto cut = Clock::now();
    std::uint64_t longestQuiet = 0;
    int sentDuring = 0;
    while (seconds(cut) < 8) {
        step(windows, &relay, 50);
        longestQuiet = std::max(longestQuiet, w.session->heardMsAgo());
        if (sentDuring < 3 && seconds(cut) > 1 + sentDuring) {
            w.session->add(act(sync::ActionKind::Send, sid("ada"), "during " + std::to_string(sentDuring)));
            ++sentDuring;
        }
    }
    CHECK(w.model.tab(ada).transcript.size() == 2);     // nothing arrived while down
    std::printf("down for 8 s: %zu datagrams dropped, longest without hearing the server %.1f s\n", relay.dropped,
        double(longestQuiet) / 1000);
    CHECK(relay.dropped > 0);
    CHECK(longestQuiet >= sync::kQuietMs);
    CHECK(!sync::linkStatus(sync::LinkPhase::Connected, "studio", longestQuiet, "").empty());

    // Back up: everything sent arrives once, in order, and the window converges.
    relay.down = false;
    const auto back = Clock::now();
    CHECK(settle([&] { return w.model.tab(ada).transcript.size() == 8 && w.session->allAcknowledged(); }));
    std::printf("converged %.2f s after the network came back\n", seconds(back));
    const auto& t = w.model.tab(ada).transcript;
    const std::vector<std::string> want = {"before", "during 0", "during 1", "during 2"};
    CHECK(t.size() == 2 * want.size());
    for (std::size_t i = 0; i < t.size() && i < 2 * want.size(); ++i)
        CHECK(i % 2 == 0 ? t[i].text == want[i / 2] : t[i].kind == EntryKind::Notice && noDriver(t[i].text));
    const sync::SessionView* v = w.session->state().find(sid("ada"));
    CHECK(sessionsAsMinted(w.session->state()));
    CHECK(v != nullptr && v->total() == 8);

    // A second, shorter cut, with a prompt queued in it.
    relay.down = true;
    const auto cut2 = Clock::now();
    w.session->add(act(sync::ActionKind::Queue, sid("ada"), "queued while down"));
    while (seconds(cut2) < 2)
        step(windows, &relay, 50);
    relay.down = false;
    CHECK(settle([&] { return w.model.tab(ada).queue.size() == 1 && w.session->allAcknowledged(); }));
    CHECK(w.model.tab(ada).transcript.size() == 8);
    w.session->shutdown();
    const auto end = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end && !w.session->shutdownDone())
        step(windows, &relay, 50);
    std::printf("outage: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}

// ---- soak ----

// The entries a window shows, by the server's transcript index, with the entries it never received (the notice of
// how many came before) left empty.
std::vector<const Entry*> byIndex(const Tab& tab) {
    std::vector<const Entry*> out;
    for (const Entry& e : tab.transcript) {
        if (e.kind == EntryKind::Notice && !noDriver(e.text)) {
            const std::size_t n = std::strtoul(e.text.c_str(), nullptr, 10);
            out.insert(out.end(), n, nullptr);
        } else {
            out.push_back(&e);
        }
    }
    return out;
}

int soak(const std::string& binary, const std::string& dir, int clients, int prompts) {
    Server server(binary, dir);
    std::vector<std::unique_ptr<Window>> owned;
    std::vector<Window*> windows;
    const auto start = Clock::now();
    for (int c = 0; c < clients; ++c) {
        owned.push_back(std::make_unique<Window>());
        link::Connect connect;
        if (!openWindow(server, "localhost", "127.0.0.1", nullptr, owned.back().get(), &connect))
            return 1;
        windows.push_back(owned.back().get());
    }
    std::printf("%d windows connected in %.2f s\n", clients, seconds(start));
    for (Window* w : windows) {
        for (const sync::Action& a : ensures()) {
            w->session->add(a);
        }
    }
    test::Rng rng{42};
    std::map<std::string, int> sends;
    std::map<std::string, int> queues;
    const auto sending = Clock::now();
    // The longest any window goes without a new state from the server, from the first prompt to convergence: what a
    // person at that window would see as the server not answering.
    std::vector<std::uint64_t> heardNum;
    for (Window* w : windows)
        heardNum.push_back(w->session->stateNum());
    std::vector<Clock::time_point> heardAt(windows.size(), sending);
    double longestGap = 0;
    auto watch = [&] {
        for (std::size_t i = 0; i < windows.size(); ++i) {
            const std::uint64_t n = windows[i]->session->stateNum();
            if (n != heardNum[i]) {
                longestGap = std::max(longestGap, std::chrono::duration<double>(Clock::now() - heardAt[i]).count());
                heardNum[i] = n;
                heardAt[i] = Clock::now();
            }
        }
    };
    std::vector<int> next(static_cast<std::size_t>(clients), 0);
    for (int p = 0; p < prompts; ++p) {
        const std::size_t c = rng.below(static_cast<std::size_t>(clients));
        const std::string tab = kAIs[rng.below(kAIs.size())].name;
        const std::string text = "c" + std::to_string(c) + "-" + std::to_string(next[c]++);
        // A few queued prompts.
        if (rng.chance(20) && queues[tab] < 8) {
            windows[c]->session->add(act(sync::ActionKind::Queue, sid(tab), text));
            ++queues[tab];
        } else {
            windows[c]->session->add(act(sync::ActionKind::Send, sid(tab), text));
            ++sends[tab];
        }
        if (rng.chance(4)) {
            step(windows, nullptr, 0);
            watch();
        }
    }
    auto converged = [&] {
        for (Window* w : windows) {
            if (!w->session->allAcknowledged())
                return false;
            for (const AIInfo& f : kAIs) {
                const sync::SessionView* v = w->session->state().find(sid(f.name));
                const std::size_t want = 2 * static_cast<std::size_t>(sends[f.name]);
                if ((v == nullptr ? 0 : v->total()) != want ||
                        (v == nullptr ? 0 : v->queue.size()) != static_cast<std::size_t>(queues[f.name]))
                    return false;
            }
        }
        return true;
    };
    // Every window hears every state the server makes: the sum of their state numbers moves with each applied prompt.
    CHECK(whileProgressing(converged, [&] {
        std::uint64_t sum = 0;
        for (Window* w : windows)
            sum += w->session->stateNum();
        return sum;
    }, [&] { step(windows, nullptr, 20); watch(); }));
    std::printf("%d prompts from %d windows applied and seen by every window in %.2f s; the longest any window went "
        "without a new state: %.2f s\n", prompts, clients, seconds(sending), longestGap);
    // Every window holds the same state (the server's), and its view agrees with every other's.
    for (Window* w : windows)
        CHECK(w->session->state() == windows[0]->session->state());
    CHECK(sessionsAsMinted(windows[0]->session->state()));
    for (const AIInfo& f : kAIs) {
        std::vector<std::vector<const Entry*>> views;
        for (Window* w : windows)
            views.push_back(byIndex(w->model.tab(tabOf(w->model, f.name))));
        const std::size_t total = 2 * static_cast<std::size_t>(sends[f.name]);
        std::size_t seenPrompts = 0;
        for (std::size_t v = 0; v < views.size(); ++v) {
            CHECK(views[v].size() == total);
            std::map<std::string, int> count;
            std::vector<int> lastSeq(static_cast<std::size_t>(clients), -1);
            for (std::size_t i = 0; i < views[v].size(); ++i) {
                const Entry* e = views[v][i];
                if (e == nullptr)
                    continue;
                // the same entry at this index in every window that shows it
                for (const auto& other : views) {
                    if (i < other.size() && other[i] != nullptr)
                        CHECK(other[i]->kind == e->kind && other[i]->text == e->text);
                }
                if (i % 2 == 1) {
                    CHECK(e->kind == EntryKind::Notice && noDriver(e->text));
                    continue;
                }
                CHECK(e->kind == EntryKind::Person);
                CHECK(++count[e->text] == 1);   // once
                const std::size_t dash = e->text.find('-');
                const std::size_t c = std::strtoul(e->text.c_str() + 1, nullptr, 10);
                const int seq = std::atoi(e->text.c_str() + dash + 1);
                if (c < lastSeq.size()) {
                    CHECK(seq > lastSeq[c]);    // each window's prompts in its order
                    lastSeq[c] = seq;
                }
                ++seenPrompts;
            }
            CHECK(windows[v]->model.tab(tabOf(windows[v]->model, f.name)).queue.size() ==
                static_cast<std::size_t>(queues[f.name]));
        }
        std::printf("tab %s: %d sent, %d queued; the windows show %zu of the sent prompts between them\n",
            f.name.c_str(), sends[f.name], queues[f.name], seenPrompts);
    }
    for (Window* w : windows)
        w->session->shutdown();
    const auto end = Clock::now() + std::chrono::seconds(3);
    auto done = [&] {
        for (Window* w : windows) {
            if (!w->session->shutdownDone())
                return false;
        }
        return true;
    };
    while (Clock::now() < end && !done())
        step(windows, nullptr, 20);
    std::printf("soak: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}

// ---- restart ----

// `nexus-server serve --dir <dir>` as this test's child, its output to the server's log, so the test can kill it; its
// HOME is `dir`/home, as the bootstrap's is, never the machine's.
pid_t startServe(const std::string& binary, const std::string& dir, const std::string& verb = "serve") {
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    const std::string log = dir + "/server.log";
    posix_spawn_file_actions_addopen(&files, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    std::vector<std::string> args = {binary, verb, "--dir", dir};
    std::vector<char*> argv;
    for (std::string& a : args)
        argv.push_back(a.data());
    argv.push_back(nullptr);
    std::vector<std::string> env = {"HOME=" + dir + "/home"};
    for (char** e = environ; *e != nullptr; ++e) {
        if (std::strncmp(*e, "HOME=", 5) != 0) {
            env.emplace_back(*e);
        }
    }
    std::vector<char*> envp;
    for (std::string& e : env) {
        envp.push_back(e.data());
    }
    envp.push_back(nullptr);
    pid_t pid = -1;
    if (posix_spawn(&pid, binary.c_str(), &files, nullptr, argv.data(), envp.data()) != 0)
        pid = -1;
    posix_spawn_file_actions_destroy(&files);
    return pid;
}

// A server answers on the socket: a `new` from now on reaches it rather than starting another.
bool answering(const std::string& dir) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = dir + "/server.sock";
    std::memcpy(addr.sun_path, path.c_str(), std::min(path.size() + 1, sizeof addr.sun_path));
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    const bool ok = connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0;
    close(fd);
    return ok;
}

// The server is killed with SIGKILL while a window is connected, and started again; a new session of the same window
// (its client id) sends every one of its actions again, under the same numbers, with one new one after them. Every
// session, queue and applied counter came through the kill: the state is all there, and only the new action is applied.
int restart(const std::string& binary, const std::string& dir) {
    Server server(binary, dir);
    mkdir(dir.c_str(), 0700);
    pid_t pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    const std::vector<std::pair<std::string, std::string>> before = {{"ada", "one"}, {"bo", "later"}, {"ada", "two"},
                                                                    {"ada", "three"}};
    auto session = [&](std::uint64_t next, Window* w) {
        link::Bootstrap b = server.bootstrap("localhost");
        b.command.insert(b.command.end(), {"--client", "window-1", "--next", std::to_string(next)});
        link::Connect connect;
        std::string why;
        if (!link::bootstrap(b, runCommand, &connect, &why)) {
            std::fprintf(stderr, "link_e2e: %s\n", why.c_str());
            return false;
        }
        w->session = std::make_unique<link::ClientSession>(connect.key, "127.0.0.1", connect.port, next);
        return true;
    };
    auto add = [](Window& w, const std::pair<std::string, std::string>& a) {
        w.session->add(act(a.first == "bo" ? sync::ActionKind::Queue : sync::ActionKind::Send, sid(a.first), a.second));
    };
    auto settle = [](Window& w, const std::function<bool()>& done) {
        std::vector<Window*> ws{&w};
        return whileProgressing(done, [&] { return w.session->stateNum() * 2 + (w.session->allAcknowledged() ? 1 : 0); },
            [&] { step(ws, nullptr, 20); });
    };
    // For as long as `seconds`, whatever happens: the timing the run itself is about.
    auto run = [](Window& w, int seconds) {
        std::vector<Window*> ws{&w};
        const auto end = Clock::now() + std::chrono::seconds(seconds);
        while (Clock::now() < end)
            step(ws, nullptr, 20);
    };
    // ada's texts, with the notice that ada has no driver as "no driver".
    auto adaTexts = [](const sync::Sessions& sessions) {
        std::vector<std::string> out;
        if (const sync::SessionView* v = sessions.find(sid("ada"))) {
            for (const sync::EntryRef& e : v->entries)
                out.push_back(e->kind == EntryKind::Notice && noDriver(e->text) ? "no driver" : e->text);
        }
        return out;
    };
    {
        Window w;
        if (!session(1, &w))
            return 1;
        for (const sync::Action& a : ensures()) {
            w.session->add(a);
        }
        for (std::size_t i = 0; i < 3; ++i)
            add(w, before[i]);
        CHECK(settle(w, [&] { return w.session->allAcknowledged() && adaTexts(w.session->state()).size() == 4; }));
        // The fourth is sent and the server killed at once: applied and durable, or not applied at all.
        add(w, before[3]);
        run(w, 1);
    }
    CHECK(kill(pid, SIGKILL) == 0);
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    std::printf("server killed with SIGKILL\n");

    pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    Window w;
    if (!session(1, &w))
        return 1;
    // The fresh sync: what was acknowledged before the kill is there before the window sends anything.
    CHECK(settle(w, [&] { return w.session->stateNum() > 0 && adaTexts(w.session->state()).size() >= 4; }));
    const std::vector<std::string> first = adaTexts(w.session->state());
    std::printf("after the restart the server holds %zu entries in ada\n", first.size());
    CHECK(first.size() == 4 || first.size() == 6);
    CHECK(sessionsAsMinted(w.session->state()));
    const sync::SessionView* bo = w.session->state().find(sid("bo"));
    CHECK(bo != nullptr && bo->queue == std::vector<std::string>{"later"});
    // Every action again, under its own number (the ensures first: they make nothing now), and an eighth.
    for (const sync::Action& a : ensures()) {
        w.session->add(a);
    }
    for (const auto& a : before)
        add(w, a);
    add(w, {"ada", "four"});
    const std::vector<std::string> want = {"one", "no driver", "two", "no driver", "three", "no driver",
                                           "four", "no driver"};
    CHECK(settle(w, [&] { return w.session->allAcknowledged() && adaTexts(w.session->state()) == want; }));
    CHECK(adaTexts(w.session->state()) == want);
    bo = w.session->state().find(sid("bo"));
    CHECK(sessionsAsMinted(w.session->state()));
    CHECK(bo != nullptr && bo->queue == std::vector<std::string>{"later"});
    CHECK(w.model.tab(tabOf(w.model, "ada")).transcript.size() == want.size());
    // A session that starts past what the server applied would skip actions: refused.
    {
        link::Bootstrap b = server.bootstrap("localhost");
        b.command.insert(b.command.end(), {"--client", "window-1", "--next", "12"});
        link::Connect connect;
        std::string why;
        CHECK(!link::bootstrap(b, runCommand, &connect, &why));
        CHECK(why.find("applied its actions up to 8") != std::string::npos);
    }
    w.session->shutdown();
    std::vector<Window*> ws{&w};
    const auto end = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end && !w.session->shutdownDone())
        step(ws, nullptr, 20);
    std::printf("restart: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;   // the Server stops the restarted server
}

} // namespace

// ---- flush: nothing of a batch leaves the server before its flush ----

std::string readFile(const std::string& path) {
    std::ifstream in(path);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return text;
}

std::size_t count(const std::string& text, const std::string& part) {
    std::size_t n = 0;
    for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
        ++n;
    }
    return n;
}

// The real server, with the store's flush gated (server/flush_gate.h). ada's driver (the fake) has answered "zero" and
// is idle, so a prompt to her is written to it in the same pass that applies the window's action. The gate holds the
// batch with "one" after its write and before its flush: for as long as it is held the driver has not been sent
// "one", the window has no state that shows it, and the action is not acknowledged. Then the batch is lost (the log
// cut back to its last flush, the server killed). Started again, the server holds "zero" and not "one"; the window
// sends its actions again under their numbers, "one" is applied, and the driver is sent each prompt once.
int flush(const std::string& binary, const std::string& dir, const std::string& fake, bool durable) {
    Server server(binary, dir);
    mkdir(dir.c_str(), 0700);
    const std::string sent = dir + "/sent";
    const std::string reply = "send\nrecord-send " + sent + "\nemit {\"kind\":\"text\",\"delta\":\"back\"}\n"
        "emit {\"kind\":\"text-end\"}\nemit {\"kind\":\"done\",\"outcome\":\"ok\"}\n";
    CHECK(writeFile(dir + "/ada.script", "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"fake\",\"features\":[\"limit\"]}\n"
        "emit {\"kind\":\"credential\",\"billing\":\"subscription\",\"plan\":\"max\"}\n" + reply + reply));
    CHECK(writeFile(dir + "/drivers", "driver fake " + fake + " --script " + dir + "/ada.script\nai ada fake " + aiDir(dir) +
        "\n"));
    const std::string gate = dir + "/gate";
    ::setenv("NEXUS_TEST_FLUSH_GATE", gate.c_str(), 1);
    pid_t pid = startServe(binary, dir);
    ::unsetenv("NEXUS_TEST_FLUSH_GATE");
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    std::uint64_t next = 1;
    std::vector<sync::Action> replay;
    auto session = [&](Window* w) {
        link::Bootstrap b = server.bootstrap("localhost");
        b.client = "window-1";
        b.next = next;
        b.durableAck = durable;
        link::Connect connect;
        std::string why;
        if (!link::bootstrap(b, runCommand, &connect, &why)) {
            std::fprintf(stderr, "link_e2e: %s\n", why.c_str());
            return false;
        }
        sync::Hello mine;
        CHECK(link::statesHello(b, &mine));
        const bool agreed = sync::takesDurableAck(connect.format, mine, connect.hello);
        CHECK(agreed == durable);
        w->session = std::make_unique<link::ClientSession>(connect.key, "127.0.0.1", connect.port,
                                                           next, connect.format, agreed);
        return true;
    };
    auto settle = [](Window& w, const std::function<bool()>& done) {
        std::vector<Window*> ws{&w};
        return whileProgressing(done, [&] { return w.session->stateNum() * 2 + (w.session->allAcknowledged() ? 1 : 0); },
            [&] { step(ws, nullptr, 20); });
    };
    auto adaTexts = [](const sync::Sessions& sessions) {
        std::vector<std::string> out;
        if (const sync::SessionView* v = sessions.find(sid("ada"))) {
            for (const sync::EntryRef& e : v->entries)
                out.push_back(e->text);
        }
        return out;
    };
    auto adaIdle = [](const sync::Sessions& sessions) {
        const sync::SessionView* v = sessions.find(sid("ada"));
        return v != nullptr && v->activity == sync::Activity::Idle;
    };
    auto all = [](Window& w, bool withOne) {
        for (const sync::Action& a : ensures()) {
            w.session->add(a);
        }
        w.session->add(act(sync::ActionKind::Send, sid("ada"), "zero"));
        if (withOne) {
            w.session->add(act(sync::ActionKind::Send, sid("ada"), "one"));
        }
    };
    const std::vector<std::string> answered = {"zero", "back"};
    {
        Window w;
        if (!session(&w))
            return 1;
        all(w, false);
        CHECK(settle(w, [&] { return w.session->allAcknowledged() && adaTexts(w.session->state()) == answered &&
            adaIdle(w.session->state()); }));
        CHECK(count(readFile(sent), "\nzero\n") == 1);
        // The next batch's flush is held.
        CHECK(writeFile(gate, "hold\n"));
        const auto number = w.session->add(act(sync::ActionKind::Send, sid("ada"), "one"));
        std::vector<Window*> ws{&w};
        CHECK(waitFor([&] { step(ws, nullptr, 20); return ::access((gate + ".reached").c_str(), F_OK) == 0; },
            kStallSeconds));
        // Held, a while: the driver would have written what it was sent by now, and the window received what was sent.
        const auto end = Clock::now() + std::chrono::seconds(2);
        while (Clock::now() < end) {
            step(ws, nullptr, 20);
        }
        CHECK(count(readFile(sent), "\none\n") == 0);
        CHECK(adaTexts(w.session->state()) == answered);
        if (durable) {
            // The writer is still held. A transport ack proves that this server kept ticking
            // the last staged state. Only the later durable counter can retire this action.
            CHECK(waitFor([&] {
                step(ws, nullptr, 20);
                return w.session->transportAcknowledged();
            }, kStallSeconds));
            next = w.session->firstUnacknowledged();
            CHECK(next == number);
            CHECK(w.session->state().nextAction() == number);
            replay = w.session->unacknowledged();
            CHECK(replay.size() == 1 && replay.front().num == number);
        } else {
            CHECK(!w.session->transportAcknowledged());
        }
        CHECK(!w.session->allAcknowledged());
        std::printf("held between the batch's write and its flush: nothing of it left the server\n");
        // The machine stops before the flush.
        CHECK(writeFile(gate, "lose\n"));
    }
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    CHECK(count(readFile(sent), "\none\n") == 0);
    ::unlink(gate.c_str());

    pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    Window w;
    if (!session(&w))
        return 1;
    // What the server holds after the crash: the durable batches, not the lost one.
    CHECK(settle(w, [&] { return w.session->stateNum() > 0 && adaTexts(w.session->state()).size() >= 2; }));
    CHECK(adaTexts(w.session->state()) == answered);
    if (durable) {
        for (const auto& held : replay) CHECK(w.session->add(held) == held.num);
    } else {
        all(w, true);
    }
    const std::vector<std::string> want = {"zero", "back", "one", "back"};
    CHECK(settle(w, [&] { return w.session->allAcknowledged() && adaTexts(w.session->state()) == want; }));
    CHECK(adaTexts(w.session->state()) == want);
    CHECK(count(readFile(sent), "\nzero\n") == 1);
    CHECK(count(readFile(sent), "\none\n") == 1);
    w.session->shutdown();
    std::vector<Window*> ws{&w};
    const auto end = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end && !w.session->shutdownDone())
        step(ws, nullptr, 20);
    std::printf("flush: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;   // the Server stops the restarted server
}

// ---- secret: a value pasted in a window reaches its account's file and nothing else ----

// A fake value of `size` bytes, made up here from `seed`: letters and digits in no pattern any other text holds.
std::string fakeValue(std::uint64_t seed, std::size_t size) {
    const char* const letters = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789";
    std::string out;
    std::uint64_t x = seed;
    while (out.size() < size) {
        x = x * 6364136223846793005ULL + 1442695040888963407ULL;
        out += letters[(x >> 33) % 56];
    }
    return out;
}

// Every regular file under `dir` but `except`, with `scan` run over each: what gives the value away, and where.
std::vector<std::string> leaksUnder(const std::string& dir, const std::string& except, const test::LeakScan& scan,
                                    int* read) {
    std::vector<std::string> found;
    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir, ec)) {
        // A link is not a file the run wrote (the signin run's bin/claude-helper is a link to the fake program, whose
        // own made-up values are in it).
        if (entry.is_symlink() || !entry.is_regular_file() || entry.path() == std::filesystem::path(except)) {
            continue;
        }
        ++*read;
        const std::string what = scan.find(readFile(entry.path().string()));
        if (!what.empty()) {
            found.push_back(entry.path().string() + ": " + what);
        }
    }
    return found;
}

// The real nexus-server (started by the test, its standard output and error to server.log) with a HOME of the test's
// own under <dir>, never the machine's: its account a1 (claude) holds an old fake login, so ada's driver (the fake,
// standing in for the claude harness) starts, and on the prompt asks for a1's oauth-token. The window, over the real
// link (ssh, mosh's transport, ServerSession::take on the server), sees the request in its state and answers it with a
// new fake value of 7919 bytes. The driver hears "stored" and nothing more; the file holds the value, mode 0600 in a
// 0700 directory. Then, with the server stopped, every other byte the run left is searched for the value (any run of 8
// of its bytes, its hex, its base64, its length beside the account's name; tests/leak_scan.h): server.log (the
// server's standard error and the driver's, which echoes each line it reads), the driver's environment, what it read,
// the store, the config, the drivers file, and the window's own state.
int secret(const std::string& binary, const std::string& dir, const std::string& fake) {
    Server server(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string home = dir + "/home";
    const std::string accounts = home + "/.nexus/server/accounts";
    const std::string file = accounts + "/a1/oauth-token";
    std::error_code ec;
    std::filesystem::create_directories(accounts + "/a1", ec);
    for (const std::string& d : {home, home + "/.nexus", home + "/.nexus/server", accounts, accounts + "/a1"}) {
        CHECK(::chmod(d.c_str(), 0700) == 0);
    }
    const std::string oldValue = fakeValue(2027, 3001);
    const std::string value = fakeValue(7919, 7919);
    CHECK(writeFile(file, oldValue));
    CHECK(::chmod(file.c_str(), 0600) == 0);
    const std::string heard = dir + "/heard";
    CHECK(writeFile(dir + "/ada.script", "option echo-input\nrecord-env " + dir + "/env\n"
        "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"fake\",\"features\":[\"limit\"]}\n"
        "emit {\"kind\":\"credential\",\"billing\":\"subscription\",\"plan\":\"max\"}\n"
        "send\nstderr the fake driver asks for a1's login\n"
        "raw {\"kind\":\"ask-secret\",\"ask\":1,\"account\":\"a1\",\"what\":\"oauth-token\",\"why\":\"the login expired\"}\n"
        "await-secret " + heard + "\n"
        "emit {\"kind\":\"text\",\"delta\":\"signed in again\"}\nemit {\"kind\":\"text-end\"}\n"
        "emit {\"kind\":\"done\",\"outcome\":\"ok\"}\n"));
    CHECK(writeFile(dir + "/drivers", "driver claude " + fake + " --script " + dir + "/ada.script --account a1\n"
        "ai ada claude " + aiDir(dir) + "\n"));
    pid_t pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));

    Window w;
    {
        const link::Bootstrap b = server.bootstrap("localhost");
        link::Connect connect;
        std::string why;
        if (!link::bootstrap(b, runCommand, &connect, &why)) {
            std::fprintf(stderr, "link_e2e: %s\n", why.c_str());
            return 1;
        }
        CHECK(connect.format >= sync::kMinPeer);
        w.session = std::make_unique<link::ClientSession>(connect.key, "127.0.0.1", connect.port, 1, connect.format);
    }
    std::vector<Window*> ws{&w};
    auto settle = [&](const std::function<bool()>& done) {
        return whileProgressing(done, [&] { return w.session->stateNum() * 2 + (w.session->allAcknowledged() ? 1 : 0); },
            [&] { step(ws, nullptr, 20); });
    };
    std::vector<std::string> states;   // every state the window held, as text
    for (const sync::Action& a : ensures()) {
        w.session->add(a);
    }
    w.session->add(act(sync::ActionKind::Send, sid("ada"), "please sign in again"));
    CHECK(settle([&] { return !w.session->state().requests().empty(); }));
    states.push_back(w.session->state().init_diff());
    std::uint64_t id = 0;
    if (w.session->state().requests().size() == 1) {
        const sync::SecretRequest r = w.session->state().requests()[0];
        CHECK(r.account == "a1" && r.what == "oauth-token" && r.askerName == "ada" && r.why == "the login expired");
        id = r.id;
    }
    CHECK(id != 0);
    // The person pastes the value and presses Enter: the window's answer goes up the link.
    sync::Action answer;
    answer.kind = sync::ActionKind::SecretAnswer;
    answer.request = id;
    answer.secret = sync::SecretValue(value);
    w.session->add(std::move(answer));
    CHECK(settle([&] {
        const sync::SessionView* v = w.session->state().find(sid("ada"));
        return w.session->allAcknowledged() && w.session->state().requests().empty() && v != nullptr &&
            v->activity == sync::Activity::Idle && v->total() >= 2 && !v->entries.empty() &&
            v->entries.back()->kind == EntryKind::AI;
    }));
    // The prompt and the AI's answer, and no note of the stored secret: the server log has it (AGENTS.md "The server
    // writes nothing of its own into a conversation"; Glenn, 2026-12-04: "remove arll these, log only.").
    if (const sync::SessionView* v = w.session->state().find(sid("ada"))) {
        for (const sync::EntryRef& e : v->entries) CHECK(e->kind != EntryKind::Notice);
    }
    states.push_back(w.session->state().init_diff());
    CHECK(readFile(heard).find("\"stored\"") != std::string::npos);
    CHECK(readFile(file) == value);
    struct stat st{};
    CHECK(::stat(file.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(::stat((accounts + "/a1").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
    std::vector<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator(accounts + "/a1", ec)) {
        names.push_back(entry.path().filename().string());
    }
    CHECK(names == std::vector<std::string>{"oauth-token"});
    w.session->shutdown();
    const auto end = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end && !w.session->shutdownDone()) {
        step(ws, nullptr, 20);
    }
    // The server stops (and its driver with it), so every file it and the driver wrote is complete.
    const CommandResult stopped = runCommand(Command{binary, {"stop", "--dir", dir}, binary + " stop --dir " + dir}, 10);
    CHECK(stopped.end == CommandResult::End::Exited && stopped.code == 0);
    int status = 0;
    waitpid(pid, &status, 0);
    const std::string log = readFile(dir + "/server.log");
    CHECK(log.find("the fake driver asks for a1's login") != std::string::npos);   // the driver's stderr is in it
    CHECK(log.find("fake driver read: ") != std::string::npos);                     // and what it read, echoed
    CHECK(readFile(dir + "/env").find("HOME=" + home) != std::string::npos);
    int read = 0;
    for (const std::string& v : {value, oldValue}) {
        const test::LeakScan scan(v, "a1");
        for (const std::string& where : leaksUnder(dir, file, scan, &read)) {
            std::fprintf(stderr, "link_e2e: a value reached %s\n", where.c_str());
            CHECK(false);
        }
        for (const std::string& s : states) {
            CHECK(!scan.in(s));
        }
        CHECK(!scan.in(stopped.out) && !scan.in(stopped.err));
    }
    CHECK(read > 10);
    std::printf("secret: %d files searched, %zu bytes of server.log; %s\n", read / 2, log.size(),
        failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;   // the Server prints server.log and removes the directory
}

// ---- AIs: the strip built from the server's list of AIs ----

// One headless window as the app opens it on a fresh install: no AI compiled in or read from any outside tool, no
// sprint board, every AI tab built from the list the server sends by the window's own code (sync/ai_strip.h
// takeAIs, which FrameHost::takeAIs calls): an ensure sent for each AI whose tab is added, and the mirror
// told of each tab removed.
struct ServerWindow {
    std::unique_ptr<link::ClientSession> session;
    Model model{{}};
    sync::Mirror mirror;
    sync::AIStrip strip;
    std::uint64_t mirroredNum = ~std::uint64_t(0);
    void after() {
        if (session->stateNum() == mirroredNum) {
            return;
        }
        mirroredNum = session->stateNum();
        const sync::Sessions& state = session->state();
        sync::takeAIs(strip, model, mirror, state, [this](sync::Action a) { session->add(a); });
        mirror.apply(model, state);
    }
};

// The AI tabs' names, in the strip's order.
std::vector<std::string> aiTabs(const Model& m) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < m.tab_count(); ++i) {
        if (m.tab(i).kind == TabKind::AI) {
            out.push_back(m.tab(i).name);
        }
    }
    return out;
}

// A fresh server under a HOME of its own in <dir>, with one AI, ada, on the fake driver (its drivers file seeds
// ais.json at the first start). A window that knows no AI connects: its strip shows ada's tab alone, a prompt
// typed there starts ada's session on the server and its driver, and the reply comes back. Then ais.json is
// edited as a person would and `nexus-server config reload` run: bo's tab appears in the open window, and once bo is
// taken out again and the config reloaded, bo's tab goes, ada's staying as it was. bo joining wakes ada, idle, with its
// friend note in a turn of its own (Hub::wakeFriends), so ada answers every send: the test waits for that turn after
// bo is first added, and reads the later replies as entries of the transcript, since a second joined note (bo added
// again) comes or not as the server's once-a-second reading of the AIs happens to fall.
int aisFromServer(const std::string& binary, const std::string& dir, const std::string& fake) {
    Server server(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string home = dir + "/home";
    std::error_code ec;
    std::filesystem::create_directories(home, ec);
    const std::string reply = "send\nemit {\"kind\":\"session\",\"id\":\"s-1\"}\n"
        "emit {\"kind\":\"text\",\"delta\":\"hello back\"}\nemit {\"kind\":\"text-end\"}\n"
        "emit {\"kind\":\"done\",\"outcome\":\"ok\"}\n";
    CHECK(writeFile(dir + "/ada.script", "option cycle\ncount-starts " + dir + "/ada.starts\n"
        "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"fake\"}\n"
        "emit {\"kind\":\"credential\",\"billing\":\"subscription\",\"plan\":\"max\"}\n" + reply));
    CHECK(writeFile(dir + "/drivers", "driver fake " + fake + " --script " + dir + "/ada.script\nai ada fake " + aiDir(dir) +
        "\n"));
    pid_t pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));

    ServerWindow w;
    {
        const link::Bootstrap b = server.bootstrap("localhost");
        link::Connect connect;
        std::string why;
        if (!link::bootstrap(b, runCommand, &connect, &why)) {
            std::fprintf(stderr, "link_e2e: %s\n", why.c_str());
            return 1;
        }
        w.session = std::make_unique<link::ClientSession>(connect.key, "127.0.0.1", connect.port, 1, connect.format);
    }
    // One round, as step() does for the other runs' windows: tick, poll for up to 20 ms, read, then take the state.
    auto stepOnce = [&] {
        link::freezeClock();
        std::string why;
        w.session->tick(&why);
        std::vector<pollfd> fds;
        for (int fd : w.session->fds()) {
            fds.push_back(pollfd{fd, POLLIN, 0});
        }
        ::poll(fds.data(), static_cast<nfds_t>(fds.size()), std::min(20, std::max(0, w.session->waitMs())));
        link::freezeClock();
        for (const pollfd& p : fds) {
            if (p.revents & POLLIN) {
                w.session->receive(&why);
            }
        }
        w.after();
    };
    // Progress is a change in what the server holds or in what it has acknowledged; a new state number alone is not
    // (the server's state numbers move on without anything in it changing), so a wait for a tab that never comes
    // fails kStallSeconds after the last change rather than at ctest's backstop.
    auto settle = [&](const std::function<bool()>& done) {
        return whileProgressing(done, [&] {
                return std::hash<std::string>{}(w.session->state().init_diff()) * 2 +
                    (w.session->allAcknowledged() ? 1 : 0);
            }, stepOnce);
    };

    // The fresh window shows ada's tab alone, from the server's list, and its ensure starts ada's session.
    CHECK(aiTabs(w.model).empty());
    CHECK(settle([&] { return w.session->state().aisKnown() && w.session->state().first("ada") != nullptr; }));
    CHECK((aiTabs(w.model) == std::vector<std::string>{"ada"}));
    CHECK(w.model.tab_count() == 1);
    const std::size_t ada = tabOf(w.model, "ada");
    const std::size_t adaId = w.model.tab(ada).id;
    const sync::SessionView* v = w.session->state().first("ada");
    CHECK(v != nullptr);
    const sync::SessionId adaSession = v != nullptr ? v->id : 0;

    // A prompt typed in it reaches ada's driver, and its reply comes back to the tab.
    w.session->add(act(sync::ActionKind::Send, adaSession, "hello"));
    CHECK(settle([&] {
        const sync::SessionView* s = w.session->state().find(adaSession);
        return w.session->allAcknowledged() && s != nullptr && s->activity == sync::Activity::Idle &&
            w.model.tab(tabOf(w.model, "ada")).transcript.size() == 2;
    }));
    const std::vector<Entry>& t = w.model.tab(tabOf(w.model, "ada")).transcript;
    CHECK(t.size() == 2 && t[0].text == "hello" && t[1].text == "hello back");

    // bo added to ais.json and the config reloaded: bo's tab appears in the open window, after ada's.
    const std::string aisJson = dir + "/nexus-config/ais.json";
    const std::string seeded = readFile(aisJson);
    const std::string list = "\"ais\": [";
    const std::size_t at = seeded.find(list);
    CHECK(at != std::string::npos);
    const std::string withBo = at == std::string::npos ? seeded : seeded.substr(0, at + list.size()) +
        "\n    {\"name\": \"bo\", \"accounts\": [], \"default\": null, \"instances\": []}," +
        seeded.substr(at + list.size());
    const Command reload{"/usr/bin/env", {"HOME=" + home, binary, "config", "reload", "--dir", dir},
        "nexus-server config reload"};
    CHECK(writeFile(aisJson, withBo));
    CommandResult r = runCommand(reload, 20);
    if (r.end != CommandResult::End::Exited || r.code != 0) {
        std::fprintf(stderr, "link_e2e: reload with bo: %s%s\n", r.out.c_str(), r.err.c_str());
        CHECK(false);
    }
    CHECK(settle([&] { return aiTabs(w.model).size() == 2; }));
    CHECK((aiTabs(w.model) == std::vector<std::string>{"ada", "bo"}));

    // bo joining wakes ada, idle, with its friend note in a turn of its own; ada answers it and stays up.
    const auto joinedAnswered = [&] {
        const sync::SessionView* s = w.session->state().find(adaSession);
        if (s == nullptr || s->activity != sync::Activity::Idle || s->entries.empty() ||
                s->entries.back()->text != "hello back")
            return false;
        for (const auto& e : s->entries)
            if (e->text.find("New AI joined: bo") != std::string::npos) return true;
        return false;
    };
    CHECK(settle(joinedAnswered));
    // Answered by ada's first driver, not by one restarted after the session broke on it (a harness error is no
    // transcript entry: the fake counts its starts).
    const auto unbroken = [&] { return readFile(dir + "/ada.starts") == "1\n"; };
    CHECK(unbroken());
    const std::size_t noted = w.model.tab(tabOf(w.model, "ada")).transcript.size();
    CHECK(noted > 2);

    // bo taken out and the config reloaded: bo's tab goes, what the person typed to bo kept by name; ada's tab is the
    // same tab, its transcript kept.
    CHECK(w.model.set_draft(tabOf(w.model, "bo"), "half a prompt for bo"));
    CHECK(writeFile(aisJson, seeded));
    r = runCommand(reload, 20);
    if (r.end != CommandResult::End::Exited || r.code != 0) {
        std::fprintf(stderr, "link_e2e: reload without bo: %s%s\n", r.out.c_str(), r.err.c_str());
        CHECK(false);
    }
    CHECK(settle([&] { return aiTabs(w.model).size() == 1; }));
    CHECK((aiTabs(w.model) == std::vector<std::string>{"ada"}));
    CHECK(w.model.tab(tabOf(w.model, "ada")).id == adaId);
    CHECK(w.model.tab(tabOf(w.model, "ada")).transcript.size() == noted);
    CHECK(w.strip.kept().count("bo") == 1 && w.strip.kept().at("bo") == "half a prompt for bo");

    // bo back in ais.json: a new tab for bo, with the draft the person left in the old one.
    CHECK(writeFile(aisJson, withBo));
    r = runCommand(reload, 20);
    if (r.end != CommandResult::End::Exited || r.code != 0) {
        std::fprintf(stderr, "link_e2e: reload with bo again: %s%s\n", r.out.c_str(), r.err.c_str());
        CHECK(false);
    }
    CHECK(settle([&] { return aiTabs(w.model).size() == 2; }));
    CHECK((aiTabs(w.model) == std::vector<std::string>{"ada", "bo"}));
    CHECK(w.model.tab(tabOf(w.model, "bo")).draft == "half a prompt for bo" && w.strip.kept().empty());

    // The same open window and server handle an application edit on the next message.
    const std::string rules = dir + "/rules";
    CHECK(::mkdir(rules.c_str(), 0700) == 0);
    CHECK(writeFile(rules + "/config.json", "{}"));
    CHECK(writeFile(rules + "/server.star", "def handle(event, state, config):\n"
        "    return [{\"op\": \"notice\", \"text\": \"handled: \" + state[\"text\"]}]\n"));
    const auto cli = (std::filesystem::path(binary).parent_path() / "nexus-policy").string();
    const auto applied = runCommand(Command{cli, {"apply", "server", rules, dir}, "apply message application"}, 20);
    CHECK(applied.end == CommandResult::End::Exited && applied.code == 0);
    // ada's answer to a second joined note may land after what is waited for here, so the transcript is searched.
    const auto shows = [&](const std::string& text) {
        const auto& transcript = w.model.tab(tabOf(w.model, "ada")).transcript;
        return w.session->allAcknowledged() &&
            std::any_of(transcript.begin(), transcript.end(), [&](const Entry& e) { return e.text == text; });
    };
    w.session->add(act(sync::ActionKind::Send, adaSession, "after edit"));
    CHECK(settle([&] { return shows("handled: after edit"); }));

    // Asking the production server for a test-only plugin reports a missing registration over the link.
    CHECK(writeFile(rules + "/server.star", "def handle(event, state, config):\n"
        "    return [{\"op\": \"native\", \"name\": \"text.sha256\"}]\n"));
    const auto rebound = runCommand(Command{cli, {"apply", "server", rules, dir}, "bind native service"}, 20);
    CHECK(rebound.end == CommandResult::End::Exited && rebound.code == 0);
    w.session->add(act(sync::ActionKind::Send, adaSession, "abc"));
    CHECK(settle([&] { return shows("No native service registered as text.sha256."); }));

    // The test host registers its own implementation against the same applied application.
    sync::MemoryStore pluginStore;
    std::string pluginPolicy;
    sync::Hub pluginHub(pluginStore, {}, nullptr, [&] { return pluginPolicy; });
    pluginHub.registerService("text.sha256", server::sha256Hex);
    CHECK(pluginHub.apply(ensures().front()));
    pluginPolicy = dir + "/policy.bundle.json";
    CHECK(pluginHub.apply(act(sync::ActionKind::Send, sid("ada"), "abc")));
    const auto* result = pluginHub.state().find(sid("ada"));
    CHECK(result && !result->entries.empty() &&
        result->entries.back()->text == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(unbroken());

    w.session->shutdown();
    const auto end = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end && !w.session->shutdownDone()) {
        stepOnce();
    }
    const CommandResult stopped = runCommand(Command{binary, {"stop", "--dir", dir}, binary + " stop --dir " + dir}, 10);
    CHECK(stopped.end == CommandResult::End::Exited && stopped.code == 0);
    int status = 0;
    waitpid(pid, &status, 0);
    std::printf("ais: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;   // the Server prints server.log and removes the directory
}

// ---- signin: in-app sign-in through the real server and the real link, with the FAKE claude ----

// The fake's values (tests/server/fake_claude.h), repeated here so that this file needs nothing of the server's tests.
const char* const kFakeState = "fakeStateQm8vTrXw4kGdHbN2pL7cJ9sZ1aE6";
const char* const kFakeCode = "fakeCodePw3kGdHbX5rT8yU2iO4mN7qW1eR9";
const char* const kFakeToken = "sk-ant-oat01-FAKEtokenZq8wX3cV6bN9mA2sD5fG7hJ1kL4pO0iUyTrEwQaSdFgHjKlZxCvBnMwPeRtYuIoPaSdFgHjKlZxCvBnMqWe-AA";

const sync::SignInOffer* offerOf(const sync::Sessions& s, std::uint64_t id) {
    for (const sync::SignInOffer& o : s.offers()) {
        if (o.id == id) {
            return &o;
        }
    }
    return nullptr;
}

sync::Action signInAction(sync::ActionKind kind, std::uint64_t id, const std::string& token,
                          const std::string& query = std::string()) {
    sync::Action a;
    a.kind = kind;
    a.request = id;
    a.text = token;
    if (!query.empty()) {
        a.secret = sync::SecretValue(query);
    }
    return a;
}

// The real nexus-server (started by the test under a HOME of its own in <dir>; its config names the FAKE claude,
// tests/server/fake_claude.cpp, as `claude`) with account a1 and no login, and two windows over the real link (ssh,
// mosh's transport): the flow is offered to both; the first claims it and its state alone carries the URL, the other
// sees it held; the first window's link ends and the flow is let go of; the second takes it over, and its state now
// carries the URL; it sends the callback up as a window on another machine would, the server replays it to the fake's
// listener, and the fake's login lands in a1's verified-claude.json, its identity as a1's email. The start offers
// nothing (a1 was refused by nobody in this run): the flow is the one an AI's `config sign-in a1` asks for, which answers
// `signed in` once it is; one for an account not set up is refused. Then, the server stopped, every file the run
// left (server.log first) and every state the second window held before it held the flow is searched for the URL's
// state, the code and the token.
//
// `leaky`: the server is nexus-server-leaky (CMakeLists.txt), which writes the forwarded query to its log; the run
// passes only when the search finds it there (the search's reversed witness).
int signin(const std::string& binary, const std::string& dir, const std::string& fakeClaude, bool leaky) {
    Server server(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string abs = std::filesystem::absolute(dir).string();
    const std::string home = dir + "/home";
    const std::string accounts = home + "/.nexus/server/accounts";
    // a1 has no email, so its sign-in goes through nexus-claude-auth (beside the server): the login is
    // verified-claude.json, and the identity the fake claude reports (work@example.test) becomes a1's email.
    const std::string file = accounts + "/a1/verified-claude.json";
    const std::string access = "fixture-access-work";
    std::error_code ec;
    std::filesystem::create_directories(accounts + "/a1", ec);
    for (const std::string& d : {home, home + "/.nexus", home + "/.nexus/server", accounts, accounts + "/a1"}) {
        CHECK(::chmod(d.c_str(), 0700) == 0);
    }
    std::filesystem::create_directories(dir + "/bin", ec);
    std::filesystem::create_symlink(fakeClaude, dir + "/bin/claude-helper", ec);
    CHECK(!ec);
    CHECK(writeFile(dir + "/config", "claude " + abs + "/bin/claude-helper\n"));
    // a1 from the drivers file's --account (the first start takes the accounts from it); no session is made, so no
    // driver starts.
    CHECK(writeFile(dir + "/drivers", "driver claude /usr/bin/false --account a1\nai ada claude " + aiDir(abs) + "\n"));
    pid_t pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));

    Window w1;
    Window w2;
    for (Window* w : {&w1, &w2}) {
        link::Connect connect;
        if (!openWindow(server, "localhost", "127.0.0.1", nullptr, w, &connect)) {
            return 1;
        }
        CHECK(connect.format >= sync::kSignInFormat);
    }
    std::vector<Window*> ws{&w1, &w2};
    std::vector<std::string> otherStates;      // every state w2 held before it held the flow
    auto settle = [&](const std::function<bool()>& done) {
        return whileProgressing(done, [&] {
            std::uint64_t p = 0;
            for (Window* w : ws) {
                p = p * 1000003 + w->session->stateNum() * 2 + (w->session->allAcknowledged() ? 1 : 0);
            }
            return p;
        }, [&] { step(ws, nullptr, 20); });
    };
    const std::string tok1 = "tokE2eWindowOne1";
    const std::string tok2 = "tokE2eWindowTwo2";

    // The start offers nothing: a1, never refused in this run, counts as signed in (Hub::refused_; the owner,
    // 2026-11-30: "Stop false signing in please. That's the bug.").
    CHECK(settle([&] { return w1.session->state().aisKnown() && w2.session->state().aisKnown(); }));
    CHECK(w1.session->state().offers().empty() && w2.session->state().offers().empty());
    // The AI's ask mints the flow; it answers once the account is signed in.
    CommandResult asked;
    std::thread ai([&] {
        asked = runCommand(Command{binary, {"config", "sign-in", "a1", "--dir", dir}, "nexus-server config sign-in a1"},
                           120);
    });
    // Offered to both: flow 1, a1's, held by no window.
    CHECK(settle([&] {
        const sync::SignInOffer* a = offerOf(w1.session->state(), 1);
        const sync::SignInOffer* b = offerOf(w2.session->state(), 1);
        return a != nullptr && b != nullptr && a->opener.empty() && b->opener.empty();
    }));
    const CommandResult nobody = runCommand(Command{binary, {"config", "sign-in", "nobody", "--dir", dir},
                                                    "nexus-server config sign-in nobody"}, 20);
    CHECK(nobody.end == CommandResult::End::Exited && nobody.code == 1 &&
          nobody.out.find("refused: no account nobody") == 0);

    // Which link gets the URL: the claiming window's alone.
    w1.session->add(signInAction(sync::ActionKind::SignInClaim, 1, tok1));
    CHECK(settle([&] {
        const sync::SignInOffer* a = offerOf(w1.session->state(), 1);
        const sync::SignInOffer* b = offerOf(w2.session->state(), 1);
        otherStates.push_back(w2.session->state().init_diff());
        return a != nullptr && !a->url.empty() && b != nullptr && b->opener == sync::kSignInHeldBy;
    }));
    sync::SignInTarget target;
    if (const sync::SignInOffer* a = offerOf(w1.session->state(), 1)) {
        CHECK(a->opener == tok1 && sync::parseSignInUrl("claude", a->url.bytes(), &target));
        CHECK(target.state == kFakeState);
    }
    if (const sync::SignInOffer* b = offerOf(w2.session->state(), 1)) {
        CHECK(b->url.empty());
    }

    // The first window's link ends: the flow is let go of, for another window to take over.
    w1.session->shutdown();
    const auto end1 = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end1 && !w1.session->shutdownDone()) {
        step(ws, nullptr, 20);
    }
    ws = {&w2};
    CHECK(settle([&] {
        const sync::SignInOffer* b = offerOf(w2.session->state(), 1);
        otherStates.push_back(w2.session->state().init_diff());
        return b != nullptr && b->opener.empty();
    }));

    // The second window takes it over: its state carries the URL now. It opens it, and the person's browser on its
    // machine is sent to the redirect, which its gate takes; it sends the query up.
    w2.session->add(signInAction(sync::ActionKind::SignInClaim, 1, tok2));
    CHECK(settle([&] {
        const sync::SignInOffer* b = offerOf(w2.session->state(), 1);
        return b != nullptr && b->opener == tok2 && !b->url.empty();
    }));
    w2.session->add(signInAction(sync::ActionKind::SignInOpened, 1, tok2));
    w2.session->add(signInAction(sync::ActionKind::SignInCallback, 1, tok2,
                                 std::string("code=") + kFakeCode + "&state=" + kFakeState));
    CHECK(settle([&] {
        return w2.session->allAcknowledged() && offerOf(w2.session->state(), 1) == nullptr &&
            readFile(file).find(access) != std::string::npos;
    }));
    CHECK(readFile(dir + "/nexus-config/accounts.json").find("\"work@example.test\"") != std::string::npos);
    CHECK(!std::filesystem::exists(accounts + "/a1/oauth-token"));
    ai.join();
    CHECK(asked.end == CommandResult::End::Exited && asked.code == 0 && asked.out == "signed in\n");
    struct stat st{};
    CHECK(::stat(file.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(!std::filesystem::exists(accounts + "/a1/.signin"));

    w2.session->shutdown();
    const auto end2 = Clock::now() + std::chrono::seconds(3);
    while (Clock::now() < end2 && !w2.session->shutdownDone()) {
        step(ws, nullptr, 20);
    }
    const CommandResult stopped = runCommand(Command{binary, {"stop", "--dir", dir}, binary + " stop --dir " + dir}, 10);
    CHECK(stopped.end == CommandResult::End::Exited && stopped.code == 0);
    int status = 0;
    waitpid(pid, &status, 0);

    const std::string log = readFile(dir + "/server.log");
    CHECK(log.find("sign-in 1: a1: captured") != std::string::npos);
    int read = 0;
    bool logLeaks = false;
    bool otherLeaks = false;
    for (const char* v : {kFakeState, kFakeCode, kFakeToken, access.c_str()}) {
        const test::LeakScan scan(v);
        logLeaks = logLeaks || scan.in(log);
        for (const std::string& where : leaksUnder(dir, file, scan, &read)) {
            if (where.rfind(dir + "/server.log", 0) != 0) {
                std::fprintf(stderr, "link_e2e: a value reached %s\n", where.c_str());
                otherLeaks = true;
            }
        }
        for (const std::string& s : otherStates) {
            otherLeaks = otherLeaks || scan.in(s);
        }
        for (const CommandResult* r : {static_cast<const CommandResult*>(&asked), &nobody, &stopped}) {
            otherLeaks = otherLeaks || scan.in(r->out) || scan.in(r->err);
        }
    }
    CHECK(!otherLeaks);
    CHECK(read > 3);
    if (leaky) {
        // The reversed witness: the leaky build's log line is found, so the search's silence below means something.
        CHECK(logLeaks);
        // Its log line is the leak: blanked, so that the Server's printing of server.log shows none of it.
        std::ofstream(dir + "/server.log", std::ios::trunc).flush();
    } else {
        CHECK(!logLeaks);
    }
    std::printf("signin%s: %d files searched, %zu bytes of server.log, %zu states of the other window; %s\n",
                leaky ? " (leaky witness)" : "", read / 3, log.size(), otherStates.size(),
                failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;   // the Server prints server.log and removes the directory
}

// ---- takeover: the window's own link reconnects when its server stops or crashes ----

// One request on the server's control socket in `dir`, and its one-line reply (empty when none answers).
std::string control(const std::string& dir, const std::string& request) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", (dir + "/server.sock").c_str());
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    std::string line;
    if (connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0) {
        const std::string out = request + "\n";
        if (write(fd, out.data(), out.size()) == static_cast<ssize_t>(out.size())) {
            char c = 0;
            while (read(fd, &c, 1) == 1 && c != '\n') {
                line += c;
            }
        }
    }
    close(fd);
    return line;
}

// ---- helper sign-in: each harness nexus signs in through its sign-in helper, end to end, with only the vendor faked ----

std::vector<std::string> filesHolding(const std::string& root, const std::string& value);

// What each harness's FAKE vendor CLI (tests/link/fake_vendor.cpp) does, and where its module keeps the login.
struct HelperHarness {
    std::string provider;
    std::string grant;      // the login, under the account's harness home (the module's grant_stamp)
    std::string value;      // a value of that login the fake writes and nothing else holds
    std::string host;       // the vendor's sign-in host the fake prints (enroll.PROVIDERS)
    std::string code;       // the device code the fake prints, when its flow shows one
};

const std::vector<HelperHarness> kHelperHarnesses = {
    {"codex", ".codex/auth.json", "fixture-codex-access-Tq4m", "auth.openai.com", ""},
    {"grok", ".grok/auth.json", "fixture-grok-key-Wd7p", "accounts.x.ai", "FXTR-0001"},
    {"muse", ".config/muse/auth.json", "fixture-muse-access-Hn2v", "auth.meta.com", ""},
    {"antigravity", ".gemini/antigravity-cli/antigravity-oauth-token", "fixture-agy-access-Lc9x",
     "accounts.google.com", ""},
};
// The code the fake Antigravity takes, as the person would paste it from Google's page.
const char* const kAgyPastedCode = "fixture-paste-code-Rb3k";

// An account enrolled on demand through the real server, its link and the real sign-in helper (enroll.py, through the
// fixture tests/link/private_signin.py), with only the vendor's CLI fake (tests/link/fake_vendor.cpp, invoked exactly
// as the harness's module invokes the real one). Codex, Grok and Muse sign in on the helper's local page, which the
// fixture opens as the person's browser would and approves as the vendor would once the page offers the vendor's
// link; Antigravity signs in by a pasted code (sync/signin.h signsInByPastedCode): the window holding the flow is given
// Google's URL, the fake asks for the code, and the window sends it over the link. Then: the login is in the account's
// own harness home and nowhere else under the run's directory (server.log, the store and the config included);
// `config sign-in` answers signed in; a fresh server on the same HOME takes it as signed in with no flow; and the
// window's SignOut (/logout) removes it and its receipt.
int helperSignIn(const std::string& binary, const std::string& dir, const std::string& python,
                 const std::string& fixture, const std::string& provider, const std::string& fakeVendor) {
    const auto harness = std::find_if(kHelperHarnesses.begin(), kHelperHarnesses.end(),
                                      [&](const HelperHarness& h) { return h.provider == provider; });
    if (harness == kHelperHarnesses.end()) {
        std::fprintf(stderr, "link_e2e: no helper harness %s\n", provider.c_str());
        return 2;
    }
    const bool pasted = sync::signsInByPastedCode(provider);
    Server server(binary, dir);
    const std::string home = dir + "/home";
    const std::string config = dir + "/nexus-config";
    std::filesystem::create_directories(home);
    std::filesystem::create_directories(config);
    const std::string account = "fixture-account";
    const std::string harnessHome = home + "/.nexus/server/harness/" + provider + "/" + account;
    const std::string grant = harnessHome + "/" + harness->grant;
    const std::string receipt = harnessHome + "/.nexus-enrolled";
    accounts::Registry registry;
    accounts::Account a{account, provider};
    a.signInOnUse = true;
    a.email = "member@example.test";
    a.label = "work";
    registry.accounts.push_back(a);
    registry.ais.push_back({"fixture-ai", {account}, account});

    CHECK(writeFile(config + "/accounts.json", accounts::accountsText(registry)));
    CHECK(writeFile(config + "/ais.json", accounts::aisText(registry)));
    // Keep the drivers command's words free of spaces even if the source tree or interpreter path contains them.
    std::filesystem::create_symlink(python, dir + "/python");
    std::filesystem::create_symlink(fixture, dir + "/enroll.py");
    const std::string vendor = dir + "/fake-" + provider;
    std::filesystem::create_symlink(fakeVendor, vendor);
    CHECK(writeFile(dir + "/drivers", "ai fixture-ai " + provider + " " + aiDir(dir) + "\nsignin " + provider + " " +
                    dir + "/python -IB " + dir + "/enroll.py " + provider + " --binary " + vendor + "\n"));
    for (int start = 0; start < 2; ++start) {
        const pid_t pid = startServe(binary, dir);
        CHECK(pid > 0 && waitFor([&] { return answering(dir); }, kStallSeconds));
        Window w;
        link::Connect connect;
        if (!openWindow(server, "localhost", "127.0.0.1", nullptr, &w, &connect)) {
            return 1;
        }
        std::vector<Window*> windows{&w};
        const auto until = [&](const std::function<bool()>& done) {
            return waitFor([&] { step(windows, nullptr, 20); return done(); }, kStallSeconds);
        };
        CHECK(until([&] { return w.session->stateNum() != 0; }));
        CHECK(w.session->state().offers().empty());
        const auto needsSignIn = [&]() -> std::optional<bool> {
            for (const auto& aiRow : w.session->state().ais())
                for (const auto& choice : aiRow.accounts)
                    if (aiRow.name == "fixture-ai" && choice.name == account) {
                        CHECK(choice.email == a.email && choice.label == a.label);
                        return choice.needsSignIn;
                    }
            return std::nullopt;
        };
        // No card at the start, with a login or without: nobody refused the account in this run (Hub::refused_; the
        // owner, 2026-11-30: "Stop false signing in please. That's the bug."). The person's claim signs it in.
        CHECK(until([&] { return needsSignIn() == false; }));
        const auto request = [&] { return control(dir, "config sign-in " + account); };
        if (start == 0) {
            CHECK(!std::filesystem::exists(grant) && !std::filesystem::exists(receipt));
            sync::Action ensure;
            ensure.kind = sync::ActionKind::Ensure;
            ensure.aiName = "fixture-ai";
            w.session->add(ensure);
            if (!until([&] {
                const auto& sessions = w.session->state().sessions();
                return sessions.size() == 1 && sessions.front()->info.account == account;
            })) {
                CHECK(false);
                return 1;
            }
            CHECK(w.session->state().offers().empty());
            // Exactly the action sent when the person activates the selected AI's Sign in card or presses Enter; a
            // window that takes a pasted code says so (frame_host.cpp).
            const std::string claim = "fixtureWindowOpener1";
            const sync::SessionId session = w.session->state().sessions().front()->id;
            auto gesture = signInAction(sync::ActionKind::SignInClaim, 0, claim);
            gesture.session = session;
            gesture.account = account;
            gesture.pastesCode = true;
            w.session->add(gesture);
            if (!until([&] {
                const auto& offers = w.session->state().offers();
                return offers.size() == 1 && offers.front().opener == claim && !offers.front().url.empty();
            })) {
                CHECK(false);
                return 1;
            }
            const auto* claimed = &w.session->state().offers().front();
            const auto flowId = claimed->id;
            CHECK(claimed->account == account && claimed->provider == provider);
            const std::string url = claimed->url.bytes();
            sync::SignInTarget target;
            if (!sync::parseSignInUrl(provider, url, &target)) {
                CHECK(false);
                return 1;
            }
            w.session->add(signInAction(sync::ActionKind::SignInOpened, flowId, claim));
            if (pasted) {
                // The vendor's own page, as the fake printed it, for the window to open where it runs; then the code
                // Google's page showed, pasted in the window, once the helper asks for it.
                CHECK(url.rfind("https://" + harness->host + "/", 0) == 0);
                CHECK(until([&] {
                    const auto& offers = w.session->state().offers();
                    return offers.size() == 1 && offers.front().codeWanted;
                }));
                auto paste = signInAction(sync::ActionKind::SignInCode, flowId, claim, kAgyPastedCode);
                paste.session = session;
                paste.account = account;
                w.session->add(paste);
            } else {
                // The helper's local page, which the fixture opens as the browser would.
                CHECK(sync::isLocalSignInPage(url));
                const auto page = runCommand(Command{python, {"-IB", fixture, "visit", url, harnessHome,
                                                              harness->host, harness->code},
                                                     "visit test sign-in page"}, 60);
                if (page.end != CommandResult::End::Exited || page.code != 0) {
                    std::fprintf(stderr, "%s", page.err.c_str());
                    CHECK(false);
                    return 1;   // the flow broke: nothing after it can hold
                }
            }
            // The flow ends with the account signed in; one that does not end is a broken flow, and nothing after it
            // can hold.
            if (!until([&] { return w.session->state().offers().empty() && needsSignIn() == false; })) {
                CHECK(false);
                return 1;
            }
            CHECK(readFile(receipt) == provider + "\n");
            // The login is the account's own: its file in the harness home, private, and the value nowhere else
            // under the run's directory; nothing of the enrollment left beside it.
            struct stat st{};
            CHECK(::stat(grant.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
            const std::string own = "home/.nexus/server/harness/" + provider + "/" + account + "/";
            const auto holders = filesHolding(dir, harness->value);
            CHECK(std::find(holders.begin(), holders.end(), own + harness->grant) != holders.end());
            for (const std::string& where : holders) {
                if (where.rfind(own, 0) != 0) {
                    std::fprintf(stderr, "link_e2e: %s's login reached %s\n", provider.c_str(), where.c_str());
                    CHECK(false);
                }
            }
            std::error_code ec;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(harnessHome, ec)) {
                const std::string name = entry.path().filename().string();
                CHECK(name.rfind(".signin-", 0) != 0 && name.rfind("fake-vendor-", 0) != 0 &&
                      name != ".nexus-enrollment-pending");
            }
            CHECK(!ec);
        }
        // Signed in, by the server's own word, and with no flow: the second start takes it from the login alone.
        CHECK(until([&] { return needsSignIn() == false && w.session->state().offers().empty(); }));
        CHECK(request() == "OK signed in");
        if (start == 1) {
            // /logout: the window's SignOut for the session's account removes the login and its receipt.
            const auto notice = [&](const std::string& text) {
                for (const auto& entry : w.session->state().sessions().front()->entries)
                    if (entry->kind == EntryKind::Notice && entry->text == text) return true;
                return false;
            };
            CHECK(until([&] { return w.session->state().sessions().size() == 1; }));
            sync::Action logout;
            logout.kind = sync::ActionKind::SignOut;
            logout.session = w.session->state().sessions().front()->id;
            logout.account = account;
            w.session->add(logout);
            CHECK(until([&] { return needsSignIn() == true && notice("Signed out of " + account + " in nexus."); }));
            CHECK(!std::filesystem::exists(grant) && !std::filesystem::exists(receipt));
            CHECK(filesHolding(dir, harness->value).empty());
        }
        w.session->shutdown();
        CHECK(until([&] { return w.session->shutdownDone(); }));
        const auto stopped = runCommand(Command{binary, {"stop", "--dir", dir}, "stop test server"}, 10);
        CHECK(stopped.end == CommandResult::End::Exited && stopped.code == 0);
        int status = 0;
        CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    std::printf("%s sign-in: %s\n", provider.c_str(), failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}

// Two browser callbacks for the same requested email. The fake provider independently chooses a different
// identity for the first and the requested one for the second. The window only knows the configured email.
int verifiedClaude(const std::string& binary, const std::string& dir, const std::string& fakeClaude) {
    Server server(binary, dir);
    const std::string config = dir + "/nexus-config";
    const std::string accounts = dir + "/home/.nexus/server/accounts";
    const std::string account = "work";
    const std::string other = "other";
    std::filesystem::create_directories(config);
    for (const auto& name : {account, other}) {
        std::filesystem::create_directories(accounts + "/" + name);
        CHECK(::chmod((accounts + "/" + name).c_str(), 0700) == 0);
        const auto file = accounts + "/" + name + "/oauth-token";
        CHECK(writeFile(file, kFakeToken));
        CHECK(::chmod(file.c_str(), 0600) == 0);
    }
    accounts::Registry registry;
    accounts::Account row{account, "claude"};
    row.email = "work@example.test";
    row.signInOnUse = true;
    // A second account of the same AI, whose email is the identity the fake provider gives for the "Other" code: a
    // sign-in started for work that comes back as it is that account's login, kept there.
    const std::string second = "second";
    accounts::Account also{second, "claude"};
    also.email = "other@example.test";
    also.signInOnUse = true;
    registry.accounts = {row, accounts::Account{other, "claude"}, also};
    registry.ais = {{"fixture-ai", {account, second}, account}, {"fixture-other", {other}, other}};
    CHECK(writeFile(config + "/accounts.json", accounts::accountsText(registry)));
    CHECK(writeFile(config + "/ais.json", accounts::aisText(registry)));
    CHECK(writeFile(dir + "/config", "claude " + fakeClaude + "\n"));
    CHECK(writeFile(dir + "/drivers", "driver claude /usr/bin/false --account work\nai fixture-ai claude " +
                    aiDir(dir) + "\nai fixture-other claude " + aiDir(dir) + "\n"));
    const pid_t pid = startServe(binary, dir);
    CHECK(pid > 0 && waitFor([&] { return answering(dir); }, kStallSeconds));
    Window w;
    link::Connect connect;
    if (!openWindow(server, "localhost", "127.0.0.1", nullptr, &w, &connect)) return 1;
    std::vector<Window*> windows{&w};
    const auto until = [&](const std::function<bool()>& done) {
        return waitFor([&] { step(windows, nullptr, 20); return done(); }, kStallSeconds);
    };
    sync::Action ensure;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "fixture-ai";
    w.session->add(ensure);
    if (!until([&] { return w.session->state().sessions().size() == 1; })) { CHECK(false); return 1; }
    const auto id = w.session->state().sessions().front()->id;
    const auto selectedNeedsLogin = [&](bool expected) {
        for (const auto& f : w.session->state().ais()) {
            for (const auto& a : f.accounts) {
                if (a.name == account) return a.email == registry.accounts.front().email && a.needsSignIn == expected;
            }
        }
        return false;
    };
    const auto notice = [&](const std::string& fragment) {
        for (const auto& entry : w.session->state().sessions().front()->entries)
            if (entry->kind == EntryKind::Notice && entry->text.find(fragment) != std::string::npos) return true;
        return false;
    };
    const std::string verified = accounts + "/" + account + "/verified-claude.json";
    // No card at the start: nobody refused work in this run (Hub::refused_; the owner, 2026-11-30: "Stop false signing
    // in please. That's the bug."). The person's claim signs it in all the same.
    CHECK(selectedNeedsLogin(false));
    for (bool wrong : {true, false}) {
        const std::string opener = "fixtureWindowOpener1";
        auto claim = signInAction(sync::ActionKind::SignInClaim, 0, opener);
        claim.session = id;
        claim.account = account;
        w.session->add(claim);
        if (!until([&] {
                const auto& offers = w.session->state().offers();
                return offers.size() == 1 && offers.front().opener == opener && !offers.front().url.empty();
            })) { CHECK(false); return 1; }
        const auto& offer = w.session->state().offers().front();
        CHECK(offer.account == account && offer.provider == "claude");
        const auto flow = offer.id;
        w.session->add(signInAction(sync::ActionKind::SignInOpened, flow, opener));
        const std::string code = std::string(kFakeCode) + (wrong ? "Other" : "");
        w.session->add(signInAction(sync::ActionKind::SignInCallback, flow, opener,
                                    "code=" + code + "&state=" + kFakeState));
        if (wrong) {
            // The browser came back as other@example.test, which is the account `second`'s email (Glenn, 2026-12-01:
            // "nexus says 'sign in with this account', i go to the browser and sign in to that account. the end." and
            // "Stop with the silly cross-account shit."). Nothing is refused: the login is kept under second, the
            // conversation moves there, and work is as it was, still to sign in. (An email that is no account's here
            // is refused by name: signin_functional_enrollment_failure, claude_auth_verified.)
            const auto onAccount = [&] { return w.session->state().sessions().front()->info.account; };
            if (!until([&] { return onAccount() == second; })) {
                CHECK(false);
                return 1;
            }
            CHECK(std::filesystem::exists(accounts + "/" + second + "/verified-claude.json"));
            CHECK(selectedNeedsLogin(false) && !std::filesystem::exists(verified));
            CHECK(readFile(accounts + "/" + account + "/oauth-token") == kFakeToken);
            CHECK(!notice("did not finish") && !notice("Could not sign in") && !notice("different email"));
            CHECK(control(dir, "config sign-in " + second) == "OK signed in");
        } else {
            if (!until([&] { return selectedNeedsLogin(false) && w.session->state().offers().empty() &&
                                    std::filesystem::exists(verified); })) { CHECK(false); return 1; }
            CHECK(std::filesystem::exists(verified) && control(dir, "config sign-in " + account) == "OK signed in");
        }
    }
    // Changing a configured email invalidates the cached login immediately, and shows no card until a turn on it is
    // refused (a new login is unknown, so signed in). Switching back recognizes the existing matching grant, without a
    // second browser approval.
    for (const bool change : {true, false}) {
        registry.accounts.front().email = change ? "new@example.test" : row.email;
        CHECK(writeFile(config + "/accounts.json", accounts::accountsText(registry)));
        const auto reload = runCommand(Command{"/usr/bin/env", {"HOME=" + dir + "/home", binary, "config", "reload",
                                               "--dir", dir}, "reload test accounts"}, 20);
        CHECK(reload.end == CommandResult::End::Exited && reload.code == 0);
        CHECK(until([&] { return selectedNeedsLogin(false); }));
        CHECK(std::filesystem::exists(verified));
    }
    sync::Action logout;
    logout.kind = sync::ActionKind::SignOut;
    logout.session = id;
    logout.account = account;
    w.session->add(logout);
    CHECK(until([&] { return selectedNeedsLogin(true) && notice("Signed out of work"); }));
    CHECK(!std::filesystem::exists(verified) && !std::filesystem::exists(accounts + "/" + account + "/oauth-token"));
    CHECK(readFile(accounts + "/" + other + "/oauth-token") == kFakeToken);
    CHECK(control(dir, "config sign-in " + other) == "OK signed in");
    w.session->shutdown();
    CHECK(until([&] { return w.session->shutdownDone(); }));
    CHECK(control(dir, "stop") == "OK");
    int status;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    return failures == 0 ? 0 : 1;
}

// ---- account-switch: one AI's conversation moved between three Claude accounts, end to end ----

// The access token the FAKE claude grants the identity <name>@example.test (tests/server/fake_claude.cpp).
std::string tokenOf(const std::string& name) { return "fixture-access-" + name; }

// Every file under `root` holding `value`, as paths relative to `root`: files themselves, never what a link names (a
// run links the fake programs it starts, whose code holds the values they write).
std::vector<std::string> filesHolding(const std::string& root, const std::string& value) {
    std::vector<std::string> out;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_symlink(ec) && it->is_regular_file(ec) &&
            readFile(it->path().string()).find(value) != std::string::npos) {
            out.push_back(std::filesystem::relative(it->path(), root).string());
        }
    }
    return out;
}

// The real nexus-server, its HOME the test's own, with three Claude accounts a1, a2 and a3, none with an email, all
// linked to ada. A sign-in is the verified Claude login (nexus-claude-auth beside the server) over the FAKE claude, in
// which the person's browser signs in as whichever identity the test's callback names (<name>@example.test), with a
// grant of that identity's own (tokenOf). ada's driver is the FAKE driver, which records at each start the login it
// would run on, read as the Claude driver reads it (the helper's `access`). A window over the real link (ssh, mosh's
// transport) sends what the app sends: a sign-in claim naming the session and the account (/login), the browser's
// callback, a prompt, a sign-out (/logout). Each case, in order:
//   1. a1 signed in as a1@example.test, which becomes a1's email, in accounts.json, the menu and the transcript;
//   2. the conversation switched from a1 to a2 while its driver runs: it stays on a1 until a2's sign-in succeeds, then
//      moves; its next driver runs on a2's login, and a1's login is nowhere but a1's own file;
//   7. a sign-in to a2 in a browser signed in as a1@example.test (the personal session left in the browser) is refused:
//      a1's identity never becomes a2's login, a2 learns no email, and the conversation stays on a1 (the server log says why);
//   4. a sign-in to a3 declined on the page changes nothing: the conversation stays on a2 and is told; a second try
//      signs a3 in and moves it;
//   3. back to a1 with no sign-in: a1's login was kept, so the conversation moves at once and no flow is offered;
//   5. /logout of a1 deletes a1's login (the others kept), and the conversation asks for a1's sign-in;
//   6. a second window connecting afterwards (the iPad reconnecting) sees the conversation on a1, a1 needing sign-in,
//      a2 and a3 signed in with their emails, and no token in anything it holds.
int accountSwitch(const std::string& binary, const std::string& dir, const std::string& fakeClaude,
                  const std::string& fakeDriver) {
    Server server(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string abs = std::filesystem::absolute(dir).string();
    const std::string home = abs + "/home";
    const std::string accounts = home + "/.nexus/server/accounts";
    const std::vector<std::string> names = {"a1", "a2", "a3"};
    std::error_code ec;
    for (const std::string& name : names) {
        std::filesystem::create_directories(accounts + "/" + name, ec);
    }
    for (const std::string& d : {home, home + "/.nexus", home + "/.nexus/server", accounts, accounts + "/a1",
                                 accounts + "/a2", accounts + "/a3"}) {
        CHECK(::chmod(d.c_str(), 0700) == 0);
    }
    CHECK(writeFile(abs + "/config", "claude " + fakeClaude + "\n"));
    accounts::Registry registry;
    for (const std::string& name : names) {
        accounts::Account a{name, "claude"};
        a.signInOnUse = true;
        registry.accounts.push_back(a);
    }
    registry.ais = {{"ada", names, "a1"}};
    const std::string config = abs + "/nexus-config";
    std::filesystem::create_directories(config, ec);
    CHECK(writeFile(config + "/accounts.json", accounts::accountsText(registry)));
    CHECK(writeFile(config + "/ais.json", accounts::aisText(registry)));
    const std::string logins = abs + "/logins";
    std::string script = "record-login " + logins + "\n"
        "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"claude\",\"features\":[\"limit\"]}\n";
    for (int i = 0; i < 8; ++i) {
        script += "send\nemit {\"kind\":\"text\",\"delta\":\"ok\"}\nemit {\"kind\":\"text-end\"}\n"
                  "emit {\"kind\":\"done\",\"outcome\":\"ok\"}\n";
    }
    CHECK(writeFile(abs + "/ada.script", script));
    CHECK(writeFile(abs + "/drivers", "driver claude " + fakeDriver + " --script " + abs + "/ada.script --account a1\n"
                    "ai ada claude " + aiDir(abs) + "\n"));
    const pid_t pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));

    Window w;
    link::Connect connect;
    if (!openWindow(server, "localhost", "127.0.0.1", nullptr, &w, &connect)) {
        return 1;
    }
    CHECK(connect.format >= sync::kSignInFormat);
    std::vector<Window*> windows{&w};
    const auto until = [&](const std::function<bool()>& done) {
        return waitFor([&] { step(windows, nullptr, 20); return done(); }, kStallSeconds);
    };
    sync::Action ensure;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    w.session->add(ensure);
    if (!until([&] { return w.session->state().sessions().size() == 1; })) {
        CHECK(false);
        return 1;
    }
    const sync::SessionId id = w.session->state().sessions().front()->id;
    const auto accountNow = [&] { return w.session->state().sessions().front()->info.account; };
    // The account's row in the menu: whether it needs sign-in, and the email it shows.
    const auto row = [&](const sync::Sessions& state, const std::string& name) -> std::optional<std::pair<bool, std::string>> {
        for (const auto& f : state.ais())
            for (const auto& a : f.accounts)
                if (f.name == "ada" && a.name == name) return std::make_pair(a.needsSignIn, a.email);
        return std::nullopt;
    };
    const auto needsSignIn = [&](const sync::Sessions& state, const std::string& name) -> std::optional<bool> {
        const auto r = row(state, name);
        return r ? std::optional<bool>(r->first) : std::nullopt;
    };
    const auto emailShown = [&](const std::string& name) {
        const auto r = row(w.session->state(), name);
        return r ? r->second : std::string("(no row)");
    };
    const auto notices = [&](const std::string& part) {
        std::size_t n = 0;
        for (const auto& e : w.session->state().sessions().front()->entries)
            if (e->kind == EntryKind::Notice && e->text.find(part) != std::string::npos) ++n;
        return n;
    };
    const auto loginFile = [&](const std::string& name) { return accounts + "/" + name + "/verified-claude.json"; };
    const auto loginOnly = [&](const std::string& name) {
        return std::vector<std::string>{".nexus/server/accounts/" + name + "/verified-claude.json"};
    };
    const auto lastLogin = [&] {
        const std::string all = readFile(logins);
        const std::size_t start = all.rfind("login ", all.size() > 1 ? all.size() - 2 : 0);
        return start == std::string::npos ? std::string() : all.substr(start, all.find('\n', start) - start);
    };
    int prompts = 0;
    // A prompt answered: the driver that answers it started (or was already running) on the session's account.
    const auto prompt = [&] {
        const std::string text = "prompt " + std::to_string(++prompts);
        w.session->add(act(sync::ActionKind::Send, id, text));
        return until([&] {
            const auto& entries = w.session->state().sessions().front()->entries;
            for (std::size_t i = 0; i + 1 < entries.size(); ++i)
                if (entries[i]->kind == EntryKind::Person && entries[i]->text == text &&
                    entries.back()->kind == EntryKind::AI && entries.back()->text == "ok" &&
                    w.session->state().sessions().front()->activity == sync::Activity::Idle)
                    return true;
            return false;
        });
    };
    int claims = 0;
    // The person's /login of `name` in ada's tab: the claim naming the session and the account, the URL opened, and the
    // browser's callback, signed in as <as>@example.test (empty: the person declined on the page). False when no flow
    // was offered for it.
    const auto login = [&](const std::string& name, const std::string& as) {
        const std::string opener = "accountSwitchOpener" + std::to_string(++claims);
        sync::Action claim = signInAction(sync::ActionKind::SignInClaim, 0, opener);
        claim.session = id;
        claim.account = name;
        w.session->add(claim);
        const sync::SignInOffer* offer = nullptr;
        if (!until([&] {
                for (const auto& o : w.session->state().offers())
                    if (o.account == name && o.opener == opener && !o.url.empty()) offer = &o;
                return offer != nullptr;
            })) {
            return false;
        }
        const std::uint64_t flow = offer->id;
        sync::SignInTarget target;
        CHECK(sync::parseSignInUrl("claude", offer->url.bytes(), &target) && target.state == kFakeState);
        w.session->add(signInAction(sync::ActionKind::SignInOpened, flow, opener));
        w.session->add(signInAction(sync::ActionKind::SignInCallback, flow, opener,
                                    std::string(as.empty() ? "error=access_denied" : "code=" + std::string(kFakeCode) +
                                    "As" + as) + "&state=" + kFakeState));
        return true;
    };

    // 1. The first account, then (below) the second and the third: each signs in to its own login, and the identity
    // it signed in as becomes its email.
    CHECK(accountNow() == "a1");
    // No card for an account nobody refused in this run (Hub::refused_; the owner, 2026-11-30: "Stop false signing in
    // please. That's the bug."): each login below is the person's own choice of the account.
    CHECK(needsSignIn(w.session->state(), "a1") == false && emailShown("a1").empty());
    CHECK(login("a1", "a1"));
    CHECK(until([&] { return needsSignIn(w.session->state(), "a1") == false && emailShown("a1") == "a1@example.test"; }));
    // Signed in: the server log has it, never the conversation (AGENTS.md "The server writes nothing of its own into a
    // conversation"; Glenn, 2026-12-04: "remove arll these, log only."); the card's email is what the person sees.
    CHECK(until([&] {
        return readFile(dir + "/server.log").find("Signed in to a1 as a1@example.test.") != std::string::npos;
    }));
    CHECK(notices("Signed in to") == 0);
    CHECK(readFile(config + "/accounts.json").find("\"a1@example.test\"") != std::string::npos);
    CHECK(prompt());
    CHECK(lastLogin() == "login a1=" + tokenOf("a1"));

    // 2. Switched from a1 to a2 with a1's driver running: on a1 until a2's sign-in succeeds, then on a2.
    CHECK(control(dir, "config sign-in a1") == "OK signed in");
    const std::size_t startsOnA1 = count(readFile(logins), "login a1=");
    // 7 first: the browser is still signed in as a1@example.test. That is a1's login, so a2 refuses it.
    CHECK(login("a2", "a1") && accountNow() == "a1");
    // Refused, and told in the server log, never in the conversation (AGENTS.md "The server writes nothing of its own
    // into a conversation"; Glenn, 2026-12-04: "remove arll these, log only.").
    CHECK(until([&] { return readFile(dir + "/server.log").find("which is a1's login") != std::string::npos; }));
    // The switch it was waiting on is dropped in the conversation, with its own cause (Hub::dropSwitches), never the
    // "Could not sign in" line.
    CHECK(until([&] { return notices("The sign-in to a2 was refused") == 1; }));
    CHECK(notices("stays on a1") == 1 && notices("Could not sign in") == 0);
    CHECK(accountNow() == "a1" && !std::filesystem::exists(loginFile("a2")));
    CHECK(needsSignIn(w.session->state(), "a2") == false && emailShown("a2").empty());
    CHECK(readFile(config + "/accounts.json").find("\"a2@example.test\"") == std::string::npos);
    CHECK((filesHolding(home, tokenOf("a1")) == loginOnly("a1")));
    // The person signs in as a2's own identity: the switch goes through.
    CHECK(login("a2", "a2") && accountNow() == "a1");
    CHECK(until([&] { return accountNow() == "a2" && emailShown("a2") == "a2@example.test"; }));
    CHECK(needsSignIn(w.session->state(), "a2") == false && notices("Signed in to") == 0);
    CHECK(until([&] {
        return readFile(dir + "/server.log").find("Signed in to a2 as a2@example.test.") != std::string::npos;
    }));
    CHECK(prompt());
    CHECK(lastLogin() == "login a2=" + tokenOf("a2"));
    CHECK(count(readFile(logins), "login a1=") == startsOnA1);
    // a1's login: its own file alone, nowhere a2's driver reads, nor anywhere else under HOME.
    CHECK((filesHolding(home, tokenOf("a1")) == loginOnly("a1")));
    CHECK((filesHolding(home, tokenOf("a2")) == loginOnly("a2")));

    // 4. A sign-in to a3 declined on the page: nothing changes, and the conversation is told it stays on a2.
    CHECK(login("a3", ""));
    CHECK(until([&] { return notices("stays on a2") == 1; }));
    CHECK(accountNow() == "a2" && !std::filesystem::exists(loginFile("a3")));
    CHECK(needsSignIn(w.session->state(), "a3") == false && needsSignIn(w.session->state(), "a2") == false);
    CHECK(prompt());
    CHECK(lastLogin() == "login a2=" + tokenOf("a2"));
    // The second try: a3 signed in, the conversation on it.
    CHECK(login("a3", "a3"));
    CHECK(until([&] { return accountNow() == "a3" && emailShown("a3") == "a3@example.test"; }));
    CHECK(prompt());
    CHECK(lastLogin() == "login a3=" + tokenOf("a3"));

    // 3. Back to a1 with no new sign-in: its login was kept, so the move is at once and no flow is offered.
    sync::Action back = signInAction(sync::ActionKind::SignInClaim, 0, "accountSwitchBack");
    back.session = id;
    back.account = "a1";
    w.session->add(back);
    CHECK(until([&] { return w.session->allAcknowledged() && accountNow() == "a1"; }));
    for (const auto& o : w.session->state().offers()) CHECK(o.account != "a1");
    CHECK(prompt());
    CHECK(lastLogin() == "login a1=" + tokenOf("a1"));
    for (const std::string& name : names) {
        CHECK((filesHolding(home, tokenOf(name)) == loginOnly(name)));
    }

    // 5. /logout of a1: its login deleted, the others kept; the conversation stays on a1, which asks for sign-in.
    sync::Action logout;
    logout.kind = sync::ActionKind::SignOut;
    logout.session = id;
    logout.account = "a1";
    w.session->add(logout);
    CHECK(until([&] { return notices("Signed out of a1") == 1 && needsSignIn(w.session->state(), "a1") == true; }));
    CHECK(!std::filesystem::exists(loginFile("a1")) && filesHolding(home, tokenOf("a1")).empty());
    CHECK((filesHolding(home, tokenOf("a2")) == loginOnly("a2")) && (filesHolding(home, tokenOf("a3")) == loginOnly("a3")));
    CHECK(accountNow() == "a1");
    CHECK(control(dir, "config sign-in a2") == "OK signed in");

    // 6. A window connecting now (the iPad again) holds the server's account state as it is, and no token.
    Window later;
    link::Connect laterConnect;
    if (!openWindow(server, "localhost", "127.0.0.1", nullptr, &later, &laterConnect)) {
        return 1;
    }
    windows.push_back(&later);
    CHECK(until([&] {
        return later.session->stateNum() != 0 && later.session->state().sessions().size() == 1 &&
            needsSignIn(later.session->state(), "a1").has_value();
    }));
    CHECK(later.session->state().sessions().front()->info.account == "a1");
    CHECK(needsSignIn(later.session->state(), "a1") == true && needsSignIn(later.session->state(), "a2") == false &&
          needsSignIn(later.session->state(), "a3") == false);
    for (const std::string& name : names) {
        CHECK(row(later.session->state(), name)->second == name + "@example.test");
        const test::LeakScan scan(tokenOf(name));
        CHECK(!scan.in(later.session->state().init_diff()) && !scan.in(w.session->state().init_diff()));
    }

    for (Window* each : windows) {
        each->session->shutdown();
    }
    CHECK(until([&] { return w.session->shutdownDone() && later.session->shutdownDone(); }));
    CHECK(control(dir, "stop") == "OK");
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    std::printf("account-switch: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}

// How many sessions the server log says were made (`new` answered): one line per CONNECT.
std::size_t sessionsLogged(const std::string& dir) {
    return static_cast<std::size_t>(count(readFile(dir + "/server.log"), " on UDP port "));
}

// The window's own link thread (link/client.h), as the app runs it, connected to a server the test started (as the
// service does). First, the server stops cleanly (ending its mosh session): while no server runs, a prompt queued in
// the window stays unacknowledged and the link's reconnect attempts (NEXUS_ASK_RUNNING=1) start no server; once the
// next server starts on the same store, the window reconnects by itself, sends the unacknowledged prompt under its own
// number, and shows the new server's state with every prompt applied once. Second, the server is killed with SIGKILL
// (no shutdown reaches the window) and started again: the window finds it lost after kQuietMs of silence, its cursor
// grey meanwhile, and reconnects the same way.
// A window that goes without a word (crashed, killed, its machine gone): its session sends nothing more and never
// shuts down. The server drops it once it has not heard it for link::kServerSilentMs, and a window after it links as
// before. A window that keeps talking, beside it, all that time, is kept.
int silentWindow(const std::string& binary, const std::string& dir) {
    Server server(binary, dir);
    Window gone;
    Window kept;
    link::Connect connect;
    CHECK(openWindow(server, "localhost", "127.0.0.1", nullptr, &gone, &connect));
    CHECK(openWindow(server, "localhost", "127.0.0.1", nullptr, &kept, &connect));
    if (failures != 0)
        return 1;
    std::vector<Window*> both{&gone, &kept};
    CHECK(waitFor([&] { step(both, nullptr, 50); return gone.session->stateNum() > 0 && kept.session->stateNum() > 0; },
        kStallSeconds));
    gone.session.reset();       // no shutdown: the window is simply gone
    std::vector<Window*> live{&kept};
    const auto cut = Clock::now();
    const std::string dropped = " not heard for ";
    CHECK(waitFor([&] { step(live, nullptr, 50); return count(readFile(dir + "/server.log"), dropped) > 0; },
        static_cast<int>(link::kServerSilentMs / 1000) + kStallSeconds));
    const double after = seconds(cut);
    std::printf("the silent window's session dropped %.1f s after it went quiet\n", after);
    CHECK(after * 1000 + 4000 >= double(link::kServerSilentMs));  // its last heartbeat was up to 3 s before the cut
    CHECK(count(readFile(dir + "/server.log"), dropped) == 1);     // only the silent one
    // The window that kept talking still has its session: it hears the server.
    step(live, nullptr, 50);
    CHECK(kept.session->heardMsAgo() < sync::kQuietMs);
    // A new window links as before.
    Window next;
    CHECK(openWindow(server, "localhost", "127.0.0.1", nullptr, &next, &connect));
    if (next.session) {
        std::vector<Window*> one{&next};
        CHECK(waitFor([&] { step(one, nullptr, 50); return next.session->stateNum() > 0; }, kStallSeconds));
    }
    std::printf("silent_window: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}

int takeover(const std::string& binary, const std::string& dir) {
    Server server(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    pid_t pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));

    Model model(kAIs, {"sprint"});
    sync::Mirror mirror;
    link::ClientLink::Options options;
    options.bootstrap = server.bootstrap("localhost");
    link::ClientLink link(options);
    link::ClientLink::Snapshot s;
    auto pump = [&] {
        if (link.poll(&s)) {
            mirror.apply(model, s.sessions);
        }
    };
    auto until = [&](const std::function<bool()>& done) {
        return whileProgressing([&] { pump(); return done(); },
            [&] { return s.stateNum * 2 + (s.acknowledged ? 1 : 0); },
            [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); });
    };
    CHECK(waitFor([&] { pump(); return s.phase == sync::LinkPhase::Connected; }, 10 + kStallSeconds * 2));
    if (s.phase != sync::LinkPhase::Connected) {
        std::fprintf(stderr, "link_e2e: the link did not connect: %s\n", s.problem.c_str());
    }
    for (const sync::Action& a : ensures()) {
        link.send(a);
    }
    link.send(act(sync::ActionKind::Send, sid("ada"), "before the stop"));
    const std::size_t ada = tabOf(model, "ada");
    CHECK(until([&] { return s.acknowledged && model.tab(ada).transcript.size() == 2; }));
    CHECK(sessionsLogged(dir) == 1);

    // Clean stop: the server ends its link session as it exits.
    CHECK(control(dir, "stop") == "OK");
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    const auto gone = Clock::now();
    // While stopped: a prompt handed to the link waits for the next session, and reconnect attempts with
    // NEXUS_ASK_RUNNING=1 start no server of their own.
    link.send(act(sync::ActionKind::Send, sid("ada"), "while stopped"));
    bool lost = false;
    const auto holdUntil = Clock::now() + std::chrono::milliseconds(600);
    while (Clock::now() < holdUntil) {
        pump();
        lost = lost || sync::linkLost(s.phase, s.heardMsAgo);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(!answering(dir));
    CHECK(lost);

    // The next server on the same store, as the service starts it.
    pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    const auto up = Clock::now();
    bool live = false;
    auto lastPrint = Clock::now();
    while (!live && seconds(gone) < 20) {
        pump();
        lost = lost || sync::linkLost(s.phase, s.heardMsAgo);
        live = sessionsLogged(dir) >= 2 && s.phase == sync::LinkPhase::Connected && s.heardMsAgo < sync::kQuietMs &&
            s.stateNum > 0 && s.reconnects >= 1;
        if (Clock::now() - lastPrint >= std::chrono::seconds(1)) {
            lastPrint = Clock::now();
            std::printf("  %.1f s after the exit: phase %d, heard %llu ms ago, state %llu, sessions made %zu\n",
                seconds(gone), static_cast<int>(s.phase), static_cast<unsigned long long>(s.heardMsAgo),
                static_cast<unsigned long long>(s.stateNum), sessionsLogged(dir));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const double ms = seconds(gone) * 1000;
    const double fromUp = std::chrono::duration<double>(Clock::now() - up).count() * 1000;
    CHECK(live);
    CHECK(lost);
    std::printf("stop to live state: %.0f ms from the old server's exit (600 ms held stopped), "
        "%.0f ms from the new one answering\n", ms, fromUp);
    // The prompt sent while stopped arrives once, then one sent now arrives once.
    CHECK(until([&] { return s.acknowledged && model.tab(ada).transcript.size() == 4; }));
    link.send(act(sync::ActionKind::Send, sid("ada"), "after the stop"));
    CHECK(until([&] { return s.acknowledged && model.tab(ada).transcript.size() == 6; }));
    {
        const std::vector<Entry>& t = model.tab(ada).transcript;
        CHECK(t.size() == 6);
        if (t.size() == 6) {
            CHECK(t[0].text == "before the stop" && t[2].text == "while stopped" && t[4].text == "after the stop");
        }
    }
    CHECK(sessionsAsMinted(s.sessions));

    // A server that ends without a word (SIGKILL: no shutdown reaches the window), and the next one started: the
    // window finds it lost by its silence (kQuietMs), its cursor grey, and reconnects by itself as before.
    CHECK(kill(pid, SIGKILL) == 0);
    CHECK(waitpid(pid, &status, 0) == pid);
    const auto killed = Clock::now();
    pid = startServe(binary, dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    const std::uint64_t before = s.reconnects;
    lost = false;
    live = false;
    while (!live && seconds(killed) < 30) {
        pump();
        lost = lost || sync::linkLost(s.phase, s.heardMsAgo);
        live = s.reconnects > before && s.phase == sync::LinkPhase::Connected && s.heardMsAgo < sync::kQuietMs &&
            s.stateNum > 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(live);
    CHECK(lost);
    std::printf("killed server to live state: %.0f ms (silence of %llu ms first)\n", seconds(killed) * 1000,
        static_cast<unsigned long long>(sync::kQuietMs));
    link.send(act(sync::ActionKind::Send, sid("ada"), "after the kill"));
    CHECK(until([&] { return s.acknowledged && model.tab(ada).transcript.size() == 8; }));
    CHECK(model.tab(ada).transcript.size() == 8);
    if (model.tab(ada).transcript.size() == 8) {
        CHECK(model.tab(ada).transcript[6].text == "after the kill");
    }
    std::printf("takeover: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;   // the link shuts down, then the Server stops the new server
}

// ---- older_server: nexus-server new of this build asking a server from before formats ----

// A stand-in for a running server from before formats, on <dir>/server.sock: it answers each request as such a server
// does, refusing one that states a format with its "unknown request" line, and answering "new" with a CONNECT line
// that states none. `nexus-server new`, asked by a window that states format 2, must ask again without it and print
// that line as it is, which the window reads as format 1.
int olderServer(const std::string& binary, const std::string& dir) {
    stopIn(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string path = dir + "/server.sock";
    const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path.c_str());
    CHECK(bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0);
    CHECK(listen(listener, 4) == 0);
    std::vector<std::string> requests;
    std::thread older([&] {
        for (int n = 0; n < 2; ++n) {
            pollfd p{listener, POLLIN, 0};
            if (::poll(&p, 1, 10000) <= 0) {
                return;
            }
            const int fd = accept(listener, nullptr, nullptr);
            std::string line;
            char c = 0;
            while (read(fd, &c, 1) == 1 && c != '\n') {
                line += c;
            }
            requests.push_back(line);
            const std::string reply = line == "new" ? "NEXUS CONNECT 60001 AbCdEfGhIjKlMnOpQrSt+/\n" :
                "ERROR unknown request; the requests are `new`, `new <client> <next>` and `stop`\n";
            [[maybe_unused]] ssize_t w = write(fd, reply.data(), reply.size());
            close(fd);
        }
    });
    const Command c{"/usr/bin/env", {"NEXUS_STATE_FORMAT=2", binary, "new", "--dir", dir},
        "env NEXUS_STATE_FORMAT=2 nexus-server new"};
    const CommandResult r = runCommand(c, 20);
    older.join();
    close(listener);
    CHECK(r.end == CommandResult::End::Exited && r.code == 0);
    CHECK(r.out == "NEXUS CONNECT 60001 AbCdEfGhIjKlMnOpQrSt+/\n");
    CHECK((requests == std::vector<std::string>{"new format 2", "new"}));
    link::Connect connect;
    CHECK(link::parseConnect("NEXUS CONNECT 60001 AbCdEfGhIjKlMnOpQrSt+/", &connect) && connect.format == 1);
    Command rm{"/bin/rm", {"-rf", dir}, "rm"};
    runCommand(rm, 5);
    std::printf("older_server: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}


// ---- install_swap: an install swaps the server under an AI mid-turn, and nothing it ran ends ----
// ---- install_stale_supervisor: under a supervisor from before the swap, install never swaps, and nothing ends ----
// ---- install_interrupt: install --interrupt never swaps; the work is stopped, and the job starts the target ----

namespace {

// install_rollback_supervised: the swap back's answer lost, as the studio's was on 2026-12-02 (the server's loop held
// by its bus hooks' rehooks past the socket's 4 s timeout). Once the rollback has begun, a `swap` asked of the server
// finds it held (SIGSTOP, to the server this test's supervisor started): the request is in its socket, its answer
// never read, and the handover sees no answer. The server is let go (SIGCONT) 6 s later, past the next status probe's
// timeout, so the handover finds its socket away while the process runs; then it takes the swap, as the studio's did.
struct LostSwapAnswer final : server::handover::ServerPort {
    std::unique_ptr<server::handover::ServerPort> inner;
    std::atomic<bool>* rollingBack;
    pid_t server;
    std::thread* release;
    LostSwapAnswer(std::unique_ptr<server::handover::ServerPort> in, std::atomic<bool>* rb, pid_t s, std::thread* rel)
        : inner(std::move(in)), rollingBack(rb), server(s), release(rel) {}
    store::Status probe(server::ServerSeen* out) override { return inner->probe(out); }
    server::handover::DrainReply requestDrain(std::string* why) override { return inner->requestDrain(why); }
    server::handover::SwapReply requestSwap(const std::string& hash, std::string* why) override {
        if (!*rollingBack || release->joinable()) return inner->requestSwap(hash, why);
        ::kill(server, SIGSTOP);
        const server::handover::SwapReply reply = inner->requestSwap(hash, why);
        std::fprintf(stderr, "link_e2e: the swap back asked of a held server: %s\n",
                     reply == server::handover::SwapReply::Closed ? "no answer" : "answered");
        const pid_t held = server;
        *release = std::thread([held] {
            std::this_thread::sleep_for(std::chrono::seconds(6));
            ::kill(held, SIGCONT);
        });
        return reply;
    }
    bool starterReads(const std::string& hash, std::string* why) override { return inner->starterReads(hash, why); }
    bool alive(pid_t p) override { return inner->alive(p); }
    store::Status stop() override { return inner->stop(); }
    server::handover::StartReply stepStart(const std::string& b, std::uint64_t e, std::uint64_t l, std::string* why) override {
        return inner->stepStart(b, e, l, why);
    }
    void keepStarted() override { inner->keepStarted(); }
    void abortStarted() override { inner->abortStarted(); }
};

// The service manager's job, for the test: this process, whose child the server is. A swap needs no start; a start
// asked of it is refused and counted, so the run fails if install asks for one. Its supervisor keeps a swapped server,
// or (keepsSwap false) is one from before the swap.
// With `serves` (install_interrupt) a start does what the job's fresh supervisor does: on a thread, it resumes the
// handover once the install's handover hands it the lock (supervision.cpp resumeIfNeeded), which starts current's server
// as this process's child.
struct ThisProcessJob final : server::install::Manager {
    int starts = 0;
    bool keepsSwap = true;
    // install_rollback_supervised: the job's process is a real `nexus-server supervise` of the build before, this
    // test's child, whose child the server is (as the studio's launch agent's was); whether it keeps a swap is read off
    // its build, as install reads a real job's.
    pid_t supervisorPid = 0;
    std::string serves;   // the server directory a start serves, or empty: a start is refused
    std::atomic<pid_t> started{0};
    std::atomic<int> resumed{-1};   // the resume's exit
    // NEXUS_E2E_PLANT=slow-resume: the resume returns late, after the target serves. install confirms the target
    // serving under the job, which can come before the job's own resume has returned (it polls the same `status`), so
    // a check of the resume's outcome reads it only once the resume has ended (awaitResume). Before 2026-12-04 the
    // check read `started` and `resumed` at once and failed whenever install's confirm won that race (CI under load:
    // amd-1, amd-2, vision; started 0, resumed -1).
    bool slowResume = false;
    std::thread supervisor;
    ~ThisProcessJob() {
        if (supervisor.joinable()) supervisor.join();
    }
    // Waits for the job's resume to end: the thread a start began ends when the resume returns (or gives up).
    void awaitResume() {
        if (supervisor.joinable()) supervisor.join();
    }
    std::optional<server::install::Job> find(std::string*) override {
        if (supervisorPid > 0) {
            return server::install::Job{"test", "this test's supervisor", true, true, supervisorPid, std::nullopt};
        }
        server::install::Job j{"test", "this test's process", true, true, ::getpid(), keepsSwap};
        return j;
    }
    bool start(std::string* why) override {
        ++starts;
        if (serves.empty()) {
            *why = "the test's job starts nothing: a swap needs no start";
            return false;
        }
        if (supervisor.joinable()) return true;   // started already: a start never restarts a running job
        supervisor = std::thread([this] {
            const std::string state = serves + "/handover/state";
            for (int i = 0; i < 3000 && ::access(state.c_str(), F_OK) == 0; ++i) {
                server::handover::Options hOpts;
                pid_t pid = -1;
                hOpts.adopted_pid_out = &pid;
                hOpts.lock_wait_ms = 50;
                server::handover::Result hr;
                const int rc = server::handover::command(serves, {"resume"}, hOpts, hr);
                for (const std::string& line : hr.err) std::fprintf(stderr, "supervisor's resume: %s\n", line.c_str());
                if (slowResume && rc != server::handover::kExitBusy) std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                if (pid > 0) started = pid;
                if (rc != server::handover::kExitBusy) {
                    resumed = rc;
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        return true;
    }
};

// A build tree of `binary` in `stage`: bin/nexus-server, its formats (`formats`, what `builds formats` printed), and a
// driver tree told apart by `marker` (so two stages are two builds), with its test evidence beside it. Its hash, or
// empty.
// `extra` are files copied into its bin/ (swap_keeps_work: the rpc driver's launcher, so a driver's resolved path names
// the build it was started from).
std::string stageBuild(const std::string& binary, const std::string& stage, const std::string& marker,
                       const std::string& formats, const std::vector<std::string>& extra = {}) {
    for (const std::string& d : {stage, stage + "/bin", stage + "/drivers"}) {
        if (::mkdir(d.c_str(), 0755) != 0 && errno != EEXIST) return {};
    }
    // On macOS the program is Nexus.app's executable, and a build signed with a team identity binds the bundle's
    // Info.plist and resources: a bare copy of the executable fails its signature and the kernel kills it at exec (the
    // studio, 2026-12-01: every install test's server SIGKILLed, an empty server log). So the stage holds the bundle
    // whole with bin/nexus-server a link into it, as docs/builds.md "Staging a build of the one program" stages one.
    // Elsewhere (Linux) the program is copied without its symbols (`strip -o`): the same code, half the bytes, and every
    // step of an install reads the build whole (this stage's hash, `builds place`'s copy and hash, `builds current`'s
    // and the install's checks). At -O0 the symbols are half of the program's 43 MB, and those reads were most of
    // each run's CPU (the linux job, 2026-12-04).
    char resolved[PATH_MAX];
    if (::realpath(binary.c_str(), resolved) == nullptr) return {};
    const std::string program = resolved;
    const std::string inBundle = ".app/Contents/MacOS/";
    const std::size_t at = program.rfind(inBundle);
    if (at != std::string::npos) {
        const std::string bundle = program.substr(0, at + 4);
        const std::string exe = program.substr(at + inBundle.size());
        if (runCommand(Command{"/usr/bin/ditto", {bundle, stage + "/Nexus.app"}, "ditto"}, 60).code != 0) return {};
        if (::symlink(("../Nexus.app/Contents/MacOS/" + exe).c_str(), (stage + "/bin/nexus-server").c_str()) != 0) return {};
    } else if (const CommandResult stripped =
                   runCommand(Command{"/usr/bin/strip", {"-o", stage + "/bin/nexus-server", program}, "strip"}, 30);
               stripped.end != CommandResult::End::Exited || stripped.code != 0) {
        std::fprintf(stderr, "link_e2e: strip -o %s/bin/nexus-server %s failed: %s%s\n", stage.c_str(), program.c_str(),
                     stripped.out.c_str(), stripped.err.c_str());
        return {};
    }
    if (!writeFile(stage + "/formats", formats) || !writeFile(stage + "/drivers/marker", marker + "\n")) return {};
    for (const std::string& file : extra) {
        const std::string to = stage + "/bin/" + std::filesystem::path(file).filename().string();
        std::error_code ec;
        if (!std::filesystem::copy_file(file, to, ec) || ::chmod(to.c_str(), 0755) != 0) return {};
    }
    // A helper of the build's own, so a driver's ServerInfo names this build's folder (`toolkit`).
    const std::string helper = stage + "/bin/nexus-tools";
    if (!writeFile(helper, "#!/bin/sh\nexit 0\n") || ::chmod(helper.c_str(), 0755) != 0) return {};
    std::string hash;
    if (!server::builds::hashTree(stage, &hash).is_ok()) return {};
    if (!writeFile(stage + ".evidence", server::builds::evidenceText(server::builds::Evidence{hash, "pass", "link_e2e install_swap"})))
        return {};
    return hash;
}

// Whether no handover holds `<dir>/handover`'s lock (as a supervisor's HandoverGate asks before it drains).
bool handoverFree(const std::string& dir) {
    const int fd = ::open((dir + "/handover").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return true;
    const bool free = ::flock(fd, LOCK_SH | LOCK_NB) == 0;
    if (free) ::flock(fd, LOCK_UN);
    ::close(fd);
    return free;
}

} // namespace

// Two builds of this nexus-server placed under <dir>, the first current and serving as this test's child (this process
// stands for the service manager's job), with ada on the fake driver and a service (a `sleep`, standing in for the
// sprint board) under it. A prompt to ada opens a turn that streams for seconds; mid-turn, `install` (installPlaced,
// with this process as the job) swaps the server to the second build. Then: the same server process; ada's driver the
// same process, never sent the prompt again, a settings line or "please continue"; the turn's text still coming after
// the swap and its done arriving; the person's entries in the transcript only the one prompt; the service's helper
// the same process; and the job never asked to start anything. After the done, the adopted driver (of the first
// build, told its helpers) is retired at idle: logged, ended, nothing shown; a second prompt starts a fresh driver,
// another process, told the second build's helpers (`toolkit` under builds/<second hash>/bin). Before 2026-12-01 the
// adopted driver kept the first build until something else ended it.
//
// `stale` (install_stale_supervisor): the job's supervisor is from before the swap, as the studio's was on 2026-11-30
// (build 89af07c1): it judges its child by the build it spawned, so a child it finds serving another build with no
// handover holding the lock is stale, and it drains it; a child the drain has not ended by the drain's deadline and a
// second more it kills, and every driver with it. This process plays that supervisor too, on a thread, with a drain of
// 0.5 s (NEXUS_DRAIN_MS) under a turn held open until the install has ended. Then the install never swaps: it asks a drain, the turn outlasts it, and
// it defers (exit 6) with nothing ended: the same server process of the first build, the same driver, the turn done
// with every word, sent once, and the supervisor never drains or kills anything. Before the fix the install swapped,
// that supervisor drained the swapped server, the confirm refused a server serving the target ("and is draining"),
// the rollback asked a swap back, and the supervisor killed the server with the turn at its deadline.
//
// `interrupt` (install_interrupt): `install --interrupt` mid-turn, where a swap would be taken. Never a swap: the
// server is asked to drain, the turn outlasts the drain (NEXUS_DRAIN_MS 0.5 s under a turn held open until the install has ended), and the operator's
// override stops it; the job (this process) starts the target, a new process of the second build, and the confirm
// passes. The server before ends with 75 (a handover's stop), nothing says it swapped, and the person's entries in the
// transcript are still only the one prompt. Before the fix --interrupt asked a swap, and the swap rested on the running
// build reading the target (the studio, 2026-11-30: it could not, refused, and a supervisor of that build halted).
//
// `idle` (install_swap_idle; the studio, 2026-12-02): bo's driver is running and idle at the swap, as aurora's was
// (her account at its usage limit), while ada's turn is open. The build swapped to retires bo's adopted driver at
// once, at its idle point (Supervisor::retireStale), as it must; the confirm takes that driver as carried through
// (the server's `processes` names it retired at idle), and the install keeps the swap. Before the fix the confirm
// read bo's driver as one that "did not go on through the swap" and rolled the install back.
int installSwap(const std::string& binary, const std::string& dir, const std::string& fake, bool stale,
                bool interrupt = false, bool idle = false, bool rollback = false) {
    Server stopper(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    CHECK(::mkdir((dir + "/home").c_str(), 0700) == 0);
    CHECK(::mkdir((dir + "/logs").c_str(), 0700) == 0);
    const auto began = std::chrono::steady_clock::now();
    // Each phase's time on standard output, so a slow run says where its time went (CI shows a failing test's output).
    auto mark = [&](const char* phase) {
        std::printf("link_e2e: %s at %.2f s\n", phase,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        std::fflush(stdout);
    };
    // The two stages are the same program: its formats are read once.
    const CommandResult formats = runCommand(Command{binary, {"builds", "formats"}, "builds formats"}, 30);
    CHECK(formats.end == CommandResult::End::Exited && formats.code == 0 &&
          formats.out.find("format server-swap ") != std::string::npos);
    if (failures != 0) {
        std::fprintf(stderr, "link_e2e: `builds formats` states no server-swap: %s\n", formats.out.c_str());
        return 1;
    }
    const std::string hashA = stageBuild(binary, dir + "/stage-a", "a", formats.out);
    const std::string hashB = stageBuild(binary, dir + "/stage-b", "b", formats.out);
    CHECK(!hashA.empty() && !hashB.empty() && hashA != hashB);
    if (failures != 0) return 1;
    for (const auto& [stage, hash] : {std::pair{dir + "/stage-a", hashA}, std::pair{dir + "/stage-b", hashB}}) {
        const CommandResult placed = runCommand(Command{binary, {"builds", "place", stage, "--evidence", stage + ".evidence",
                                                                 "--dir", dir}, "builds place"}, 60);
        CHECK(placed.code == 0 && placed.out.find("tested") != std::string::npos);
    }
    CHECK(runCommand(Command{binary, {"builds", "current", hashA, "--dir", dir}, "builds current"}, 60).code == 0);
    mark("two builds staged and placed");

    // ada's prompt "go" opens one long answer: its first half 100 ms a word (30 words; 40, 50 ms a word, under the stale
    // supervisor and --interrupt), so words are still coming while the install runs, then it holds the turn open until
    // the install has ended (go-on), so the turn is open at the swap however long the install takes, then the second
    // half 10 ms a word. Any other prompt (the fresh driver's "again", or the note a restarted server sends) is answered
    // with every word at once: what those turns check is who answers and what is shown, not the pace. Before
    // 2026-12-04 the second half went at the first's pace and the fresh driver replayed the whole long turn, about half
    // of each run's time (link_e2e_install_* took ~20 s each in the linux job at -O0).
    const std::string sent = dir + "/sent";
    const bool longTurn = stale || interrupt;
    const int wordCount = longTurn ? 40 : 30;
    const std::string lastWord = "w" + std::to_string(wordCount) + " ";
    std::string words;
    std::string firstHalf;
    for (int i = 1; i <= wordCount; ++i) {
        words += "w" + std::to_string(i) + " ";
        if (i == wordCount / 2) firstHalf = words;
    }
    const std::string secondHalf = words.substr(firstHalf.size());
    const std::string goOn = dir + "/go-on";
    constexpr std::uint64_t kStaleDrainMs = 500;
    if (longTurn) ::setenv("NEXUS_DRAIN_MS", std::to_string(kStaleDrainMs).c_str(), 1);
    CHECK(writeFile(dir + "/ada.script",
        "option echo-input\n"
        "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"fake\",\"features\":[\"limit\"]}\n"
        "emit {\"kind\":\"credential\",\"billing\":\"subscription\",\"plan\":\"max\"}\n"
        "prompt go\nrecord-send " + sent + "\nstream " + std::string(longTurn ? "50" : "100") + " \"" + firstHalf +
        "\"\nawait-file " + goOn + "\nstream 10 \"" + secondHalf + "\"\nemit {\"kind\":\"done\",\"outcome\":\"ok\"}\n"
        "send\nstream 0 \"" + words + "\"\nemit {\"kind\":\"done\",\"outcome\":\"ok\"}\n"
        // bo's prompt (idle): answered at once, the driver left running and idle.
        "prompt hi\nstream 0 \"hello \"\nemit {\"kind\":\"done\",\"outcome\":\"ok\"}\n"));
    std::string boLine;
    if (idle) {
        std::filesystem::create_directories(dir + "/work-bo");
        boLine = "ai bo fake " + dir + "/work-bo\n";
    }
    CHECK(writeFile(dir + "/drivers", "driver fake " + fake + " --script " + dir + "/ada.script\nai ada fake " + aiDir(dir) + "\n" +
                                          boLine));
    const std::string services = dir + "/services.json";
    CHECK(writeFile(services,
        "{\"version\": 1, \"services\": [{\"name\": \"board\", \"owner\": \"nexus-server\", \"enabled\": true, "
        "\"every\": 0, \"argv\": [\"/bin/sleep\", \"600\"], \"cwd\": \"" + dir + "\", \"env\": {\"HOME\": \"" + dir +
        "/home\", \"PATH\": \"/usr/bin:/bin\"}, \"log\": \"" + dir + "/logs/board.log\"}]}\n"));
    CHECK(::chmod(services.c_str(), 0600) == 0);
    // The fake driver's harness reports all its work (it runs none between turns): retired at idle, as the server's
    // config says (docs/builds.md, retire-at-idle).
    CHECK(writeFile(dir + "/config", "retire-at-idle fake\n"));

    // rollback: a real supervisor of the first build, as the service manager's job runs one, starts the server as its
    // child; otherwise the server is this test's child.
    const pid_t supervisor = rollback ? startServe(dir + "/current/bin/nexus-server", dir, "supervise") : 0;
    const pid_t served = rollback ? 0 : startServe(dir + "/current/bin/nexus-server", dir);
    CHECK(rollback ? supervisor > 0 : served > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    if (failures != 0) return 1;
    std::unique_ptr<server::install::Control> control = server::install::makeControl(dir);
    pid_t pid = served;
    if (rollback) {
        server::ServerSeen first;
        CHECK(control->status(&first).is_ok() && first.serving && first.pid > 0);
        pid = first.pid;
        CHECK(server::install::makeOs()->parent(pid) == supervisor);
        if (failures != 0) return 1;
    }

    // The window's own link thread, as the app runs it: the swap ends its link session with the old image (a link is
    // not carried across the exec), and it reconnects to the same process by itself, as after any takeover.
    Model model(kAIs, {"sprint"});
    sync::Mirror mirror;
    link::ClientLink::Options linkOptions;
    linkOptions.bootstrap = stopper.bootstrap("localhost");
    linkOptions.bootstrap.local = true;
    link::ClientLink link(linkOptions);
    link::ClientLink::Snapshot s;
    auto pump = [&] {
        if (link.poll(&s)) {
            mirror.apply(model, s.sessions);
        }
    };
    auto until = [&](const std::function<bool()>& done) {
        return whileProgressing([&] { pump(); return done(); },
            [&] { return s.stateNum * 2 + (s.acknowledged ? 1 : 0); },
            [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); });
    };
    auto adaView = [&]() -> const sync::SessionView* { return s.sessions.find(sid("ada")); };
    auto adaText = [&] {
        std::string out;
        if (const sync::SessionView* v = adaView()) {
            for (const sync::EntryRef& e : v->entries)
                if (e->kind == EntryKind::AI) out += e->text;
        }
        return out;
    };
    CHECK(waitFor([&] { pump(); return s.phase == sync::LinkPhase::Connected; }, 10 + kStallSeconds * 2));
    if (s.phase != sync::LinkPhase::Connected) {
        std::fprintf(stderr, "link_e2e: the link did not connect: %s\n", s.problem.c_str());
        return 1;
    }
    for (const sync::Action& a : ensures()) link.send(a);
    auto boText = [&] {
        std::string out;
        if (const sync::SessionView* v = s.sessions.find(sid("bo"))) {
            for (const sync::EntryRef& e : v->entries)
                if (e->kind == EntryKind::AI) out += e->text;
        }
        return out;
    };
    auto boIdle = [&] {
        const sync::SessionView* v = s.sessions.find(sid("bo"));
        return v != nullptr && v->activity == sync::Activity::Idle;
    };
    if (idle) {
        // bo answers one prompt, and its driver stays, idle, as aurora's did on the studio.
        link.send(act(sync::ActionKind::Send, sid("bo"), "hi"));
        CHECK(until([&] { return boText() == "hello " && boIdle(); }));
    }
    link.send(act(sync::ActionKind::Send, sid("ada"), "go"));
    // The turn open, a few words in.
    CHECK(until([&] { return adaText().find("w3 ") != std::string::npos; }));
    mark("ada's turn open");

    server::install::Processes before;
    bool known = false;
    std::string why;
    CHECK(control->processes(&before, &known, &why));
    CHECK(before.pid == pid && before.drivers.count(sid("ada")) == 1 && before.services.count("board") == 1);
    CHECK(before.drivers.count(sid("bo")) == (idle ? 1u : 0u));
    if (failures != 0) return 1;
    const pid_t driver = before.drivers.at(sid("ada"));
    const pid_t boDriver = idle ? before.drivers.at(sid("bo")) : 0;
    const pid_t board = before.services.at("board");

    // The supervisor from before the swap (stale), on a thread of its own while the install runs and after.
    std::atomic<bool> watching{stale};
    std::atomic<bool> supDrained{false};
    std::atomic<bool> supKilled{false};
    std::unique_ptr<server::install::Control> supControl = server::install::makeControl(dir);
    std::thread staleSupervisor([&] {
        std::chrono::steady_clock::time_point drainAt;
        while (watching) {
            if (!supDrained) {
                server::ServerSeen look;
                if (supControl->status(&look).is_ok() && look.serving && !look.build.empty() && look.build != hashA &&
                    handoverFree(dir)) {
                    (void)runCommand(Command{binary, {"drain", "--dir", dir}, "drain"}, 30);
                    supDrained = true;
                    drainAt = std::chrono::steady_clock::now();
                    std::fprintf(stderr, "link_e2e: the supervisor from before the swap drained its child, serving %s\n",
                                 look.build.c_str());
                }
            } else if (std::chrono::steady_clock::now() - drainAt >= std::chrono::milliseconds(kStaleDrainMs + 1000)) {
                if (::kill(pid, 0) == 0) {
                    ::kill(pid, SIGKILL);
                    supKilled = true;
                    std::fprintf(stderr, "link_e2e: the supervisor from before the swap killed its child at the drain's "
                                         "deadline\n");
                }
                watching = false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    });

    // The install, on a thread, while the window's link runs on.
    ::setenv("HOME", (dir + "/home").c_str(), 1);
    ThisProcessJob job;
    job.keepsSwap = !stale;
    job.supervisorPid = supervisor;
    if (interrupt) job.serves = dir;
    if (const char* plant = std::getenv("NEXUS_E2E_PLANT"); plant != nullptr && std::string(plant) == "slow-resume") {
        job.slowResume = true;
    }
    // The server before is this process's child: reaped when it ends, with its status.
    std::atomic<int> beforeExit{-1};
    std::thread reaper([&] {
        if (!interrupt) return;
        int status = 0;
        if (::waitpid(pid, &status, 0) == pid) beforeExit = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    });
    server::install::Result result;
    std::atomic<bool> installed{false};
    std::atomic<bool> rollingBack{false};
    std::thread released;   // lets the held server go (rollback)
    int rc = -1;
    std::thread installer([&] {
        // The server is this test's child: the session it must run in is this test's (no login session under ssh
        // or a CI job).
        server::install::Options options;
        options.session = server::install::thisSession();
        options.interrupt = interrupt;
        // NEXUS_E2E_PLANT=retired-lost plants the confirm before 2026-12-02 (install.h Fault::RetiredLost), so a run
        // by hand shows install_swap_idle red without the fix: the swap rolled back over bo's retired driver.
        if (const char* plant = std::getenv("NEXUS_E2E_PLANT"); plant != nullptr && std::string(plant) == "retired-lost") {
            options.fault = server::install::Fault::RetiredLost;
        }
        // install_rollback_supervised forces the rollback the studio's install took on 2026-12-02 the same way: the
        // confirm before #704 reads bo's driver, retired at idle by the target, as lost.
        if (rollback) {
            options.fault = server::install::Fault::RetiredLost;
            options.hook = [&rollingBack](const std::string& event) {
                std::fprintf(stderr, "link_e2e: install: %s\n", event.c_str());
                std::fflush(stderr);
                if (event == "rollback") rollingBack = true;
            };
            options.wrap_server = [&](std::unique_ptr<server::handover::ServerPort> inner)
                -> std::unique_ptr<server::handover::ServerPort> {
                return std::make_unique<LostSwapAnswer>(std::move(inner), &rollingBack, pid, &released);
            };
        }
        rc = server::install::installPlaced(dir, dir + "/home", hashB, job, result, options);
        installed = true;
    });
    while (!installed) {
        pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    installer.join();
    mark("install ended");
    if (released.joinable()) released.join();
    // Swapped, its turn still open: `nexus-server stale` names the adopted driver and why it is kept.
    if (!interrupt && rc == server::install::kExitOk &&
        readFile(dir + "/server.log").find("swapped from " + hashA) != std::string::npos) {
        const CommandResult listed = runCommand(Command{binary, {"stale", "--dir", dir}, "nexus-server stale"}, 30);
        std::printf("nexus-server stale: %s", listed.out.c_str());
        CHECK(listed.code == 0 && listed.out.find(" ada (fake): driver ") != std::string::npos &&
              listed.out.find("runs build " + hashA + ", kept: a turn is open\n") != std::string::npos);
    }
    // The install has ended: the turn goes on.
    CHECK(writeFile(goOn, "go on\n"));
    for (const std::string& line : result.out) std::printf("install: %s\n", line.c_str());
    for (const std::string& line : result.err) std::fprintf(stderr, "install: %s\n", line.c_str());
    if (interrupt) {
        watching = false;
        staleSupervisor.join();
        CHECK(rc == server::install::kExitOk);
        // install's confirm can see the target serving before the job's resume returns: the resume's outcome is read
        // once it has ended (with NEXUS_E2E_PLANT=slow-resume, a read without this wait is red every run).
        job.awaitResume();
        CHECK(job.starts == 1 && job.resumed == 0 && job.started > 0 && job.started != pid);
        bool saidInterrupt = false;
        for (const std::string& line : result.out) saidInterrupt = saidInterrupt || line.find("--interrupt: no swap") == 0;
        CHECK(saidInterrupt);
        server::ServerSeen seen;
        CHECK(control->status(&seen).is_ok() && seen.serving && seen.build == hashB && seen.pid == job.started);
        reaper.join();
        CHECK(beforeExit == 75);
        const std::string log = readFile(dir + "/server.log");
        CHECK(log.find("swapped from") == std::string::npos);
        // The window's link reaches the new server; the person's entries are still only the one prompt.
        CHECK(until([&] {
            const sync::SessionView* v = adaView();
            return v != nullptr && s.phase == sync::LinkPhase::Connected && v->activity == sync::Activity::Idle;
        }));
        std::vector<std::string> persons;
        if (const sync::SessionView* v = adaView()) {
            for (const sync::EntryRef& e : v->entries)
                if (e->kind == EntryKind::Person) persons.push_back(e->text);
        }
        CHECK(persons == std::vector<std::string>{"go"});
        mark("checked");
        std::printf("install_interrupt: %s\n", failures == 0 ? "ok" : "FAILED");
        return failures == 0 ? 0 : 1;
    }
    reaper.join();
    if (rollback) {
        // Rolled back by a swap: the same server process serves the first build again, under the same supervisor,
        // which was never ended; the job was never asked to start anything; ada's turn, open through both swaps, goes
        // on to its done with every word, sent once, and nothing in the log says a turn was cut.
        watching = false;
        staleSupervisor.join();
        const bool supervisorAlive = ::kill(supervisor, 0) == 0;
        std::printf("install exit %d, the job asked to start %d times, its supervisor %s\n", rc, job.starts,
                    supervisorAlive ? "still running" : "ended");
        CHECK(rc == server::install::kExitRolledBack);
        CHECK(job.starts == 0);
        CHECK(supervisorAlive);
        CHECK(rollingBack);
        bool saidRolledBack = false;
        for (const std::string& line : result.out) saidRolledBack = saidRolledBack || line.find("rolled back to " + hashA) == 0;
        CHECK(saidRolledBack);
        server::ServerSeen seen;
        CHECK(control->status(&seen).is_ok() && seen.serving && seen.build == hashA && seen.pid == pid);
        server::install::Processes after;
        CHECK(control->processes(&after, &known, &why));
        CHECK(after.pid == pid && after.drivers.count(sid("ada")) == 1 && after.drivers.at(sid("ada")) == driver);
        CHECK(after.services.count("board") == 1 && after.services.at("board") == board);
        CHECK(until([&] {
            const sync::SessionView* v = adaView();
            return v != nullptr && adaText().find(lastWord) != std::string::npos && v->activity == sync::Activity::Idle;
        }));
        CHECK(adaText() == words);
        CHECK(::kill(pid, 0) == 0 && ::kill(supervisor, 0) == 0);
        const std::string sentText = readFile(sent);
        CHECK(count(sentText, "send ") == 1 && count(sentText, "\ngo\n") == 1);
        const std::string log = readFile(dir + "/server.log");
        CHECK(log.find("swapped from " + hashA) != std::string::npos && log.find("swapped from " + hashB) != std::string::npos);
        CHECK(log.find("turn cut short") == std::string::npos);
        // The supervisor this test started ends with its server: stopped, then waited for (only that process).
        (void)runCommand(Command{binary, {"stop", "--dir", dir}, "stop"}, 30);
        int status = 0;
        if (!waitFor([&] { return ::waitpid(supervisor, &status, WNOHANG) == supervisor; }, kStallSeconds)) {
            ::kill(supervisor, SIGKILL);
            (void)::waitpid(supervisor, &status, 0);
        }
        mark("checked");
        std::printf("install_rollback_supervised: %s\n", failures == 0 ? "ok" : "FAILED");
        return failures == 0 ? 0 : 1;
    }
    if (stale) {
        // Not swapped: drained, the turn outlasted the drain, deferred; the same process serves the first build.
        CHECK(rc == server::install::kExitDeferred);
        CHECK(job.starts == 0);
        bool saidNotSwapped = false;
        for (const std::string& line : result.out) saidNotSwapped = saidNotSwapped || line.find("not swapped: ") == 0;
        CHECK(saidNotSwapped);
        server::ServerSeen seen;
        CHECK(control->status(&seen).is_ok() && seen.serving && seen.build == hashA && seen.pid == pid);
        server::install::Processes after;
        CHECK(control->processes(&after, &known, &why));
        CHECK(after.drivers.count(sid("ada")) == 1 && after.drivers.at(sid("ada")) == driver);
        // The turn goes on to its done, every word, while the supervisor watches past its drain's deadline.
        CHECK(until([&] {
            const sync::SessionView* v = adaView();
            return v != nullptr && adaText().find(lastWord) != std::string::npos && v->activity == sync::Activity::Idle;
        }));
        watching = false;
        staleSupervisor.join();
        CHECK(!supDrained && !supKilled);
        CHECK(::kill(pid, 0) == 0 && ::kill(driver, 0) == 0 && ::kill(board, 0) == 0);
        CHECK(adaText() == words);
        const std::string sentText = readFile(sent);
        CHECK(count(sentText, "send ") == 1 && count(sentText, "\ngo\n") == 1);
        std::vector<std::string> persons;
        if (const sync::SessionView* v = adaView()) {
            for (const sync::EntryRef& e : v->entries)
                if (e->kind == EntryKind::Person) persons.push_back(e->text);
        }
        CHECK(persons == std::vector<std::string>{"go"});
        const std::string log = readFile(dir + "/server.log");
        CHECK(log.find("swapped from") == std::string::npos && log.find("turn cut short") == std::string::npos);
        mark("checked");
        std::printf("install_stale_supervisor: %s\n", failures == 0 ? "ok" : "FAILED");
        return failures == 0 ? 0 : 1;
    }
    watching = false;
    staleSupervisor.join();
    std::printf("install exit %d, the job asked to start %d times\n", rc, job.starts);
    CHECK(rc == server::install::kExitOk);
    CHECK(job.starts == 0);
    bool saidSwapped = false;
    for (const std::string& line : result.out)
        saidSwapped = saidSwapped || line.find("swapped in place: 1 drivers and 1 services") == 0;
    CHECK(saidSwapped);

    // The same process, now of the second build, with the same driver and service.
    server::ServerSeen seen;
    CHECK(control->status(&seen).is_ok() && seen.serving && seen.build == hashB && seen.pid == pid);
    server::install::Processes after;
    CHECK(control->processes(&after, &known, &why));
    CHECK(after.drivers.count(sid("ada")) == 1 && after.drivers.at(sid("ada")) == driver);
    CHECK(after.services.count("board") == 1 && after.services.at("board") == board);
    CHECK(::kill(driver, 0) == 0 && ::kill(board, 0) == 0);
    if (idle) {
        // bo's adopted driver, idle at the swap, was retired at once by the build swapped to: the server says so, the
        // install says so, and nothing was rolled back.
        CHECK(after.drivers.count(sid("bo")) == 0);
        CHECK(after.retired.count(sid("bo")) == 1 && after.retired.at(sid("bo")) == boDriver);
        bool saidRetired = false;
        for (const std::string& line : result.out) {
            saidRetired = saidRetired || (line.find("1 idle driver of the build before retired at idle") != std::string::npos &&
                                          line.find("session " + std::to_string(sid("bo"))) != std::string::npos);
        }
        CHECK(saidRetired);
        const std::string boRetired = "driver " + std::to_string(boDriver) + " retired at idle: it runs build " + hashA +
                                      ", the server " + hashB;
        CHECK(readFile(dir + "/server.log").find(boRetired) != std::string::npos);
        CHECK(readFile(dir + "/server.log").find("swapped from " + hashB) == std::string::npos);   // never rolled back
        CHECK(waitFor([&] { return ::kill(boDriver, 0) != 0; }, kStallSeconds));
    }

    // The turn was open at the swap, and goes on after it: every word, then its done (idle).
    const std::string log = readFile(dir + "/server.log");
    const std::size_t swapped =
        log.find("swapped from " + hashA + ": " + std::string(idle ? "2 drivers" : "1 driver") + ", 1 service adopted");
    CHECK(swapped != std::string::npos);
    const std::string atSwap = adaText();
    std::printf("ada's turn when the install ended: %zu bytes shown\n", atSwap.size());
    CHECK(atSwap.find("w30 ") == std::string::npos);
    CHECK(until([&] {
        const sync::SessionView* v = adaView();
        return v != nullptr && adaText().find(lastWord) != std::string::npos && v->activity == sync::Activity::Idle;
    }));
    std::printf("ada's turn at its done: %zu bytes shown, after %llu reconnects\n", adaText().size(),
        static_cast<unsigned long long>(s.reconnects));
    CHECK(adaText() == words);

    // Sent once: nothing written to the driver after the swap (no prompt again, no settings line, no "please continue").
    const std::string sentText = readFile(sent);
    CHECK(count(sentText, "send ") == 1 && count(sentText, "\ngo\n") == 1);
    const std::string finalLog = readFile(dir + "/server.log");
    if (swapped != std::string::npos) {
        // The driver echoes each line it reads into this log: the prompt's send, once, before the swap.
        // (and bo's, idle, before it)
        CHECK(count(finalLog.substr(0, swapped), "fake driver read: {\"kind\":\"send\"") == (idle ? 2u : 1u));
        const std::string afterSwap = finalLog.substr(swapped);
        CHECK(count(afterSwap, "fake driver read:") == 0);
        CHECK(afterSwap.find("interrupted") == std::string::npos && afterSwap.find("continue") == std::string::npos);
    }
    // In the transcript, the person's entries are the one prompt, and nothing else was shown.
    std::vector<std::string> persons;
    std::size_t notices = 0;
    if (const sync::SessionView* v = adaView()) {
        for (const sync::EntryRef& e : v->entries) {
            if (e->kind == EntryKind::Person) persons.push_back(e->text);
            if (e->kind == EntryKind::Notice) ++notices;
        }
    }
    CHECK(persons == std::vector<std::string>{"go"});
    CHECK(notices == 0);
    // The service's helper is the same process, still running.
    CHECK(::kill(board, 0) == 0);

    // The adopted driver still runs the first build and was told its helpers. Idle now, it is retired quietly: logged,
    // ended, nothing shown and the activity grey; the next prompt starts a fresh driver, told the second build's helpers.
    const std::string toolkitA = "builds/" + hashA + "/bin/nexus-tools";
    const std::string toolkitB = "builds/" + hashB + "/bin/nexus-tools";
    if (swapped != std::string::npos) CHECK(finalLog.substr(0, swapped).find(toolkitA) != std::string::npos);
    const std::string retiredLine = "driver " + std::to_string(driver) + " retired at idle: it runs build " + hashA +
                                    ", the server " + hashB;
    CHECK(waitFor([&] { return readFile(dir + "/server.log").find(retiredLine) != std::string::npos; }, kStallSeconds));
    server::install::Processes retired;
    CHECK(waitFor([&] {
        return control->processes(&retired, &known, &why) && retired.drivers.count(sid("ada")) == 0;
    }, kStallSeconds));
    pump();
    if (const sync::SessionView* v = adaView()) {
        CHECK(v->activity == sync::Activity::Idle);
        for (const sync::EntryRef& e : v->entries) CHECK(e->kind != EntryKind::Notice);   // nothing shown for it
    }
    link.send(act(sync::ActionKind::Send, sid("ada"), "again"));
    CHECK(until([&] {
        const sync::SessionView* v = adaView();
        return v != nullptr && adaText() == words + words && v->activity == sync::Activity::Idle;
    }));
    server::install::Processes fresh;
    CHECK(control->processes(&fresh, &known, &why));
    CHECK(fresh.pid == pid && fresh.drivers.count(sid("ada")) == 1 && fresh.drivers.at(sid("ada")) != driver);
    const std::string retiredLog = readFile(dir + "/server.log");
    const std::size_t retiredAt = retiredLog.find(retiredLine);
    if (retiredAt != std::string::npos) {
        const std::string afterRetire = retiredLog.substr(retiredAt);
        CHECK(afterRetire.find(toolkitB) != std::string::npos && afterRetire.find(toolkitA) == std::string::npos);
        CHECK(count(afterRetire, "fake driver read: {\"kind\":\"send\"") == 1);
        CHECK(afterRetire.find("turn cut short") == std::string::npos);
    }
    std::vector<std::string> personsAfter;
    std::size_t noticesAfter = 0;
    if (const sync::SessionView* v = adaView()) {
        for (const sync::EntryRef& e : v->entries) {
            if (e->kind == EntryKind::Person) personsAfter.push_back(e->text);
            if (e->kind == EntryKind::Notice) ++noticesAfter;
        }
    }
    CHECK((personsAfter == std::vector<std::string>{"go", "again"}));
    CHECK(noticesAfter == 0);
    if (idle) {
        // bo's next prompt starts a fresh driver of the second build, and nothing was shown for the retirement.
        if (const sync::SessionView* v = s.sessions.find(sid("bo"))) {
            for (const sync::EntryRef& e : v->entries) CHECK(e->kind != EntryKind::Notice);
        }
        link.send(act(sync::ActionKind::Send, sid("bo"), "hi"));
        CHECK(until([&] { return boText() == "hello hello " && boIdle(); }));
        server::install::Processes boFresh;
        CHECK(control->processes(&boFresh, &known, &why));
        CHECK(boFresh.drivers.count(sid("bo")) == 1 && boFresh.drivers.at(sid("bo")) != boDriver);
        CHECK(readFile(dir + "/server.log").find("turn cut short") == std::string::npos);
    }
    std::printf("ada's driver %d retired at idle; the fresh driver %d runs %s\n", static_cast<int>(driver),
                fresh.drivers.count(sid("ada")) == 1 ? static_cast<int>(fresh.drivers.at(sid("ada"))) : -1, hashB.c_str());

    mark("checked");
    std::printf("%s: %s\n", idle ? "install_swap_idle" : "install_swap", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;   // the link shuts down, then the Server stops the swapped server
}

// ---- swap_keeps_work: a swap keeps both kinds of AI's work: open turns, background agents, their wakes ----
// ---- swap_refused_keeps_work: a target that takes no swap: the install defers, and nothing is cut ----

namespace {

// Each line of `text` that holds every one of `parts`.
std::vector<std::string> linesWith(const std::string& text, const std::vector<std::string>& parts) {
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        const std::string line = text.substr(at, end - at);
        bool all = true;
        for (const std::string& p : parts) all = all && line.find(p) != std::string::npos;
        if (all) out.push_back(line);
        at = end + 1;
    }
    return out;
}

} // namespace

// Two placed builds of this server under <dir>, the first current and serving as this test's child (this process the
// service manager's job, as in install_swap), with two AIs, one of each kind of harness nexus retires differently:
//
//   ada  harness `claude`, on the fake driver scripted as the Claude driver reports a turn with a background task
//        (docs/driver-protocol.md, child-agents, busy, "Waking the AI"): child-agents 1 mid-turn, the turn's done with
//        the task still counted, then at the test's moment child-agents 0, busy and the wake its result gives. The real
//        Claude driver runs offline only over its scripted query (drivers/claude/test/fake-main.ts), which scripts no
//        background task, and only after `npm ci && npm run build`, which the functional jobs do not run.
//   bo   harness `codex`, on the real rpc driver (drivers/rpc) over the offline Codex fake (fake_harness.py) replaying
//        Codex 0.167.2's own recording of a sub-agent that outlives its turn (tests/link/swap_rpc_driver.py).
//
// A prompt to each opens a turn held open, each with a background agent running; mid-turn `install` swaps the server
// to the second build. Then: the same server process, of the second build; the same two driver processes; each turn
// goes on to its done with every word after the swap, its agent still counted after it (`nexus-server stale` says why
// each adopted driver is kept); each agent then ends and its result comes back as a wake, whose turn the new image
// opens on the adopted driver and which ends with its reply. Each driver's whole input (ada's echoed into the server's
// log, bo's copied by its launcher) holds the prompt once, the wake's send after the swap and nothing else: no prompt
// again, no settings line, no "please continue" (kInterruptedPrompt). The person's entries are only the prompts the
// test sent, and nothing is shown as a notice. Then bo's adopted driver, idle, is retired at idle (rpc harnesses
// report all their live work) and its next prompt starts a fresh driver, another process, from the second build's
// bin/; ada's is never retired (a Claude driver does not report Monitor watchers or schedules): it is kept, said so,
// and its next prompt runs on the same adopted process, written once.
//
// `refused` (swap_refused_keeps_work): the second build's formats state no server-swap, so the server is never swapped
// to it: the handover asks a drain (NEXUS_DRAIN_MS 0.5 s), both turns and agents outlast it, and install defers (exit
// 6). Then: the same server process of the first build, the same drivers, both turns done with every word, both wakes
// arriving and answered, nothing written again, and the server still serving after the AIs are idle.
int swapKeepsWork(const std::string& binary, const std::string& dir, const std::string& fake, const std::string& python,
                  const std::string& rpc, const std::string& launcher, bool refused) {
    Server stopper(binary, dir);
    // Each line out as it is written, so a run cut short by its timeout still says how far it came.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    for (const char* d : {"/home", "/logs", "/bo", "/work-ada", "/work-bo"}) CHECK(::mkdir((dir + d).c_str(), 0700) == 0);
    const auto began = std::chrono::steady_clock::now();
    const char* name = refused ? "swap_refused_keeps_work" : "swap_keeps_work";
    auto mark = [&](const char* phase) {
        std::printf("link_e2e: %s at %.2f s\n", phase,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        std::fflush(stdout);
    };
    const CommandResult formats = runCommand(Command{binary, {"builds", "formats"}, "builds formats"}, 30);
    CHECK(formats.end == CommandResult::End::Exited && formats.code == 0 &&
          formats.out.find("format server-swap ") != std::string::npos);
    if (failures != 0) return 1;
    // refused: the target's formats without server-swap, which the handover never swaps to (docs/builds.md, The swap).
    std::string formatsB;
    for (const std::string& line : linesWith(formats.out, {})) {
        if (!refused || line.rfind("format server-swap ", 0) != 0) formatsB += line + "\n";
    }
    const std::string hashA = stageBuild(binary, dir + "/stage-a", "a", formats.out, {launcher});
    const std::string hashB = stageBuild(binary, dir + "/stage-b", "b", formatsB, {launcher});
    CHECK(!hashA.empty() && !hashB.empty() && hashA != hashB);
    if (failures != 0) return 1;
    for (const std::string& stage : {dir + "/stage-a", dir + "/stage-b"}) {
        const CommandResult placed = runCommand(Command{binary, {"builds", "place", stage, "--evidence", stage + ".evidence",
                                                                 "--dir", dir}, "builds place"}, 60);
        CHECK(placed.code == 0 && placed.out.find("tested") != std::string::npos);
    }
    CHECK(runCommand(Command{binary, {"builds", "current", hashA, "--dir", dir}, "builds current"}, 60).code == 0);
    if (failures != 0) return 1;
    mark("two builds staged and placed");

    // bo's account, harness fake and recording (swap_rpc_driver.py prepare): the sub-agent's path and result.
    const std::string state = dir + "/bo";
    const CommandResult prepared =
        runCommand(Command{python, {launcher, "prepare", rpc, state, dir + "/home"}, "swap_rpc_driver.py prepare"}, 60);
    CHECK(prepared.end == CommandResult::End::Exited && prepared.code == 0);
    const std::vector<std::string> said = linesWith(prepared.out, {});
    CHECK(said.size() == 2);
    if (failures != 0) {
        std::fprintf(stderr, "link_e2e: swap_rpc_driver.py prepare: %s%s\n", prepared.out.c_str(), prepared.err.c_str());
        return 1;
    }
    const std::string agentPath = said[0];
    const std::string agentResult = said[1];

    // ada's script: the turn's first half, its background task counted, held until the install has ended (go-on), the
    // second half and the done with the task still counted; held again until the test lets the task end (ada-agent-go),
    // then the task's end, busy, and the wake, as the Claude driver writes them; the wake's turn and "again" answered.
    std::string words;
    std::string firstHalf;
    for (int i = 1; i <= 30; ++i) {
        words += "w" + std::to_string(i) + " ";
        if (i == 15) firstHalf = words;
    }
    const std::string secondHalf = words.substr(firstHalf.size());
    const std::string goOn = dir + "/go-on";
    const std::string adaAgentGo = dir + "/ada-agent-go";
    const std::string sentAda = dir + "/sent-ada";
    const std::string adaWake = "1 sub-agent finished:\\n- watcher: BG-RESULT-ADA";
    if (refused) ::setenv("NEXUS_DRAIN_MS", "500", 1);
    CHECK(writeFile(dir + "/ada.script",
        "option echo-input\n"
        "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"claude\",\"features\":[\"limit\"]}\n"
        "emit {\"kind\":\"credential\",\"billing\":\"subscription\",\"plan\":\"max\"}\n"
        "prompt go\nrecord-send " + sentAda + "\nstream 30 \"" + firstHalf + "\"\n"
        "emit {\"kind\":\"child-agents\",\"count\":1,\"labels\":[\"watcher\"]}\n"
        "await-file " + goOn + "\nstream 10 \"" + secondHalf + "\"\nemit {\"kind\":\"done\",\"outcome\":\"ok\"}\n"
        "await-file " + adaAgentGo + "\nemit {\"kind\":\"child-agents\",\"count\":0}\n"
        "emit {\"kind\":\"busy\",\"busy\":true}\nemit {\"kind\":\"wake\",\"prompt\":\"" + adaWake + "\"}\n"
        "prompt again\nrecord-send " + sentAda + "\nstream 0 \"again-ada \"\nemit {\"kind\":\"done\",\"outcome\":\"ok\"}\n"
        "send\nrecord-send " + sentAda + "\nemit {\"kind\":\"busy\",\"busy\":false}\nstream 0 \"woke-ada \"\n"
        "emit {\"kind\":\"done\",\"outcome\":\"ok\"}\n"));
    // bo's driver through current/: a driver started after the swap runs the second build's launcher.
    CHECK(writeFile(dir + "/drivers",
        "driver claude " + fake + " --script " + dir + "/ada.script\n"
        "driver codex " + python + " " + dir + "/current/bin/swap_rpc_driver.py " + rpc + " " + state + "\n"
        "ai ada claude " + dir + "/work-ada\nai bo codex " + dir + "/work-bo\n" +
        (refused ? std::string() : "driver grok " + fake + " --script " + dir + "/cy.script\nai cy grok " + dir + "/work-cy\n")));
    // cy (not refused): a session archived (Command-W) after its driver answered one prompt, just before the swap. Its
    // supervisor stays in the drivers after its driver ends, and the store holds no closed session: a record naming it
    // was refused by both images and ended every driver (the studio, 2026-12-05; models/SwapAdopt.tla RecordHeld).
    CHECK(refused || (::mkdir((dir + "/work-cy").c_str(), 0700) == 0 &&
        writeFile(dir + "/cy.script",
            "emit {\"kind\":\"hello\",\"protocol\":1,\"harness\":\"grok\",\"features\":[\"limit\"]}\n"
            "emit {\"kind\":\"credential\",\"billing\":\"subscription\",\"plan\":\"max\"}\n"
            "prompt hi\nstream 0 \"cy-done \"\nemit {\"kind\":\"done\",\"outcome\":\"ok\"}\n")));

    const pid_t pid = startServe(dir + "/current/bin/nexus-server", dir);
    CHECK(pid > 0);
    CHECK(waitFor([&] { return answering(dir); }, kStallSeconds));
    if (failures != 0) return 1;
    std::unique_ptr<server::install::Control> control = server::install::makeControl(dir);

    Model model(kAIs, {"sprint"});
    sync::Mirror mirror;
    link::ClientLink::Options linkOptions;
    linkOptions.bootstrap = stopper.bootstrap("localhost");
    linkOptions.bootstrap.local = true;
    link::ClientLink link(linkOptions);
    link::ClientLink::Snapshot s;
    auto pump = [&] {
        if (link.poll(&s)) mirror.apply(model, s.sessions);
    };
    auto view = [&](const char* ai) { return s.sessions.find(sid(ai)); };
    // Progress is the two transcripts growing (entries and text), never the state number alone: a driver started and
    // ended over and over (a fault this test exists to catch) changes the state for ever and shows nothing, and the
    // wait fails kStallSeconds after the last word.
    auto grown = [&] {
        std::uint64_t n = 0;
        for (const char* ai : {"ada", "bo"}) {
            if (const sync::SessionView* v = view(ai)) {
                n += v->total();
                for (const sync::EntryRef& e : v->entries) n += e->text.size();
            }
        }
        return n;
    };
    auto until = [&](const std::function<bool()>& done) {
        return whileProgressing([&] { pump(); return done(); }, grown,
            [] { std::this_thread::sleep_for(std::chrono::milliseconds(5)); });
    };
    auto text = [&](const char* ai) {
        std::string out;
        if (const sync::SessionView* v = view(ai)) {
            for (const sync::EntryRef& e : v->entries)
                if (e->kind == EntryKind::AI) out += e->text;
        }
        return out;
    };
    auto agents = [&](const char* ai) {
        const sync::SessionView* v = view(ai);
        return v == nullptr ? 0u : v->activeAgents;
    };
    auto idle = [&](const char* ai) {
        const sync::SessionView* v = view(ai);
        return v != nullptr && v->activity == sync::Activity::Idle && v->activeAgents == 0 && v->queue.empty();
    };
    auto persons = [&](const char* ai) {
        std::vector<std::string> out;
        if (const sync::SessionView* v = view(ai)) {
            for (const sync::EntryRef& e : v->entries)
                if (e->kind == EntryKind::Person) out.push_back(e->text);
        }
        return out;
    };
    auto notices = [&](const char* ai) {
        std::size_t n = 0;
        if (const sync::SessionView* v = view(ai)) {
            for (const sync::EntryRef& e : v->entries) n += e->kind == EntryKind::Notice ? 1 : 0;
        }
        return n;
    };
    CHECK(waitFor([&] { pump(); return s.phase == sync::LinkPhase::Connected; }, 10 + kStallSeconds * 2));
    if (s.phase != sync::LinkPhase::Connected) {
        std::fprintf(stderr, "link_e2e: the link did not connect: %s\n", s.problem.c_str());
        return 1;
    }
    for (const sync::Action& a : ensures()) link.send(a);
    link.send(act(sync::ActionKind::Send, sid("ada"), "go"));
    link.send(act(sync::ActionKind::Send, sid("bo"), "go"));
    // Both turns open, each with its background agent counted (the session's active agents: the turn and the agent):
    // ada's first half shown, bo's sub-agent started and its first words shown (the recording's turn up to its end,
    // held there).
    const std::string boReply = "Reply \xe2\x9c\x85";
    const bool opened = until([&] {
        return text("ada") == firstHalf && agents("ada") == 2 && agents("bo") == 2 && text("bo") == "bo-before-swap ";
    });
    CHECK(opened);
    if (!opened) {
        std::fprintf(stderr, "link_e2e: the turns did not open: ada %u agents, \"%s\"; bo %u agents, \"%s\"\n%s\n",
                     agents("ada"), text("ada").c_str(), agents("bo"), text("bo").c_str(),
                     readFile(dir + "/server.log").c_str());
        return 1;
    }
    const std::string boAtSwap = text("bo");
    mark("both turns open, each with a background agent");
    if (!refused) {
        // cy answers one prompt, then its session is archived: its driver ends, and the swap comes after.
        link.send(act(sync::ActionKind::Send, sid("cy"), "hi"));
        const bool cyDone = waitFor([&] {
            pump();
            const sync::SessionView* v = view("cy");
            if (v == nullptr || v->activity != sync::Activity::Idle) return false;
            for (const sync::EntryRef& e : v->entries)
                if (e->kind == EntryKind::AI && e->text == "cy-done ") return true;
            return false;
        }, kStallSeconds);
        CHECK(cyDone);
        if (!cyDone) {
            std::fprintf(stderr, "link_e2e: cy did not answer\n%s\n", readFile(dir + "/server.log").c_str());
            return 1;
        }
        const sync::SessionId cy = sid("cy");
        link.send(act(sync::ActionKind::Close, cy, "archive"));
        CHECK(waitFor([&] { pump(); return view("cy") == nullptr; }, kStallSeconds));
        mark("cy's session archived");
    }

    server::install::Processes before;
    bool known = false;
    std::string why;
    CHECK(control->processes(&before, &known, &why));
    CHECK(before.pid == pid && before.drivers.count(sid("ada")) == 1 && before.drivers.count(sid("bo")) == 1);
    if (failures != 0) return 1;
    const pid_t adaDriver = before.drivers.at(sid("ada"));
    const pid_t boDriver = before.drivers.at(sid("bo"));

    // The install, on a thread, while the window's link runs on.
    ::setenv("HOME", (dir + "/home").c_str(), 1);
    ThisProcessJob job;
    server::install::Result result;
    std::atomic<bool> installed{false};
    int rc = -1;
    std::thread installer([&] {
        server::install::Options options;
        options.session = server::install::thisSession();
        rc = server::install::installPlaced(dir, dir + "/home", hashB, job, result, options);
        installed = true;
    });
    while (!installed) {
        pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    installer.join();
    mark("install ended");
    for (const std::string& line : result.out) std::printf("install: %s\n", line.c_str());
    for (const std::string& line : result.err) std::fprintf(stderr, "install: %s\n", line.c_str());
    std::printf("install exit %d, the job asked to start %d times\n", rc, job.starts);
    CHECK(job.starts == 0);
    const std::string hashNow = refused ? hashA : hashB;
    CHECK(rc == (refused ? server::install::kExitDeferred : server::install::kExitOk));
    server::ServerSeen seen;
    CHECK(control->status(&seen).is_ok() && seen.serving && seen.build == hashNow && seen.pid == pid);
    server::install::Processes after;
    CHECK(control->processes(&after, &known, &why));
    CHECK(after.pid == pid && after.drivers.count(sid("ada")) == 1 && after.drivers.at(sid("ada")) == adaDriver);
    CHECK(after.drivers.count(sid("bo")) == 1 && after.drivers.at(sid("bo")) == boDriver);
    const std::string logAtInstall = readFile(dir + "/server.log");
    // The archived session never reaches the record: nothing refused, nothing dropped.
    CHECK(logAtInstall.find("the swap record was refused") == std::string::npos);
    CHECK(logAtInstall.find("the swap record's entry for this session is dropped") == std::string::npos);
    CHECK(refused || logAtInstall.find("the session was closed: its driver is ended") != std::string::npos);
    const std::size_t swapped = logAtInstall.find("swapped from " + hashA + ": 2 drivers, 0 services adopted");
    if (refused) {
        CHECK(logAtInstall.find("swapped from") == std::string::npos);
    } else {
        CHECK(swapped != std::string::npos);
        // Both adopted drivers kept while their turns are open.
        const CommandResult listed = runCommand(Command{binary, {"stale", "--dir", dir}, "nexus-server stale"}, 30);
        std::printf("nexus-server stale: %s", listed.out.c_str());
        CHECK(listed.code == 0 && linesWith(listed.out, {" ada (claude): driver ", "runs build " + hashA}).size() == 1 &&
              linesWith(listed.out, {" bo (codex): driver ", "runs build " + hashA, "kept: a turn is open"}).size() == 1);
    }
    // Nothing of either turn's rest has come: each was held open across the install.
    CHECK(text("ada") == firstHalf && text("bo") == boAtSwap && text("bo").find(boReply) == std::string::npos);
    if (failures != 0) {
        std::fprintf(stderr, "%s\n", readFile(dir + "/server.log").c_str());
        return 1;
    }

    // The turns go on: every word, then each done, with each background agent still counted after it (one active agent
    // and no turn: working, not idle).
    CHECK(writeFile(goOn, "go on\n"));
    CHECK(writeFile(state + "/turn-go", "go on\n"));
    CHECK(until([&] {
        return text("ada") == words && text("bo").size() > boAtSwap.size() && text("bo").find(boReply) != std::string::npos;
    }));
    CHECK(until([&] {
        const sync::SessionView* a = view("ada");
        const sync::SessionView* b = view("bo");
        return a != nullptr && b != nullptr && a->activity != sync::Activity::Idle &&
               b->activity != sync::Activity::Idle && agents("ada") == 1 && agents("bo") == 1;
    }));
    std::printf("ada's turn at its done: \"%s\"; bo's: \"%s\"\n", text("ada").c_str(), text("bo").c_str());
    CHECK(text("bo") == boAtSwap + boReply);
    if (!refused) {
        const CommandResult listed = runCommand(Command{binary, {"stale", "--dir", dir}, "nexus-server stale"}, 30);
        std::printf("nexus-server stale: %s", listed.out.c_str());
        CHECK(linesWith(listed.out, {" ada (claude): driver " + std::to_string(adaDriver),
                                     "kept: its harness runs work between turns its driver does not report"}).size() == 1);
        CHECK(linesWith(listed.out, {" bo (codex): driver " + std::to_string(boDriver),
                                     "kept: 1 child agents or background programs run"}).size() == 1);
    }
    mark("both turns done, their agents running");

    // The agents end: each result comes back as a wake, its turn opened on the adopted driver and answered.
    CHECK(writeFile(adaAgentGo, "go\n"));
    CHECK(writeFile(state + "/agent-go", "go\n"));
    CHECK(until([&] {
        return text("ada") == words + "woke-ada " && count(text("bo"), boReply) == 2 && idle("ada") && idle("bo");
    }));
    std::printf("after the wakes: ada \"%s\"; bo \"%s\"\n", text("ada").c_str(), text("bo").c_str());
    mark("both wakes answered");

    // Sent once. ada's input, echoed into the server's log: the prompt's send before the swap, the wake's after, and
    // nothing else written after the swap.
    const std::string sentAdaText = readFile(sentAda);
    CHECK(count(sentAdaText, "send ") == 2 && count(sentAdaText, "\ngo\n") == 1);
    const std::string log = readFile(dir + "/server.log");
    const std::string adaReads = "fake driver read:";
    CHECK(linesWith(log, {adaReads, "\"kind\":\"send\"", "\"prompt\":\"go"}).size() == 1);
    const std::vector<std::string> adaWakes = linesWith(log, {adaReads, "\"kind\":\"send\"", "\"wake\":true"});
    CHECK(adaWakes.size() == 1 && adaWakes[0].find("BG-RESULT-ADA") != std::string::npos);
    if (!refused && swapped != std::string::npos) {
        const std::string afterSwap = log.substr(swapped);
        const std::vector<std::string> readAfter = linesWith(afterSwap, {adaReads});
        CHECK(readAfter.size() == 1 && readAfter[0].find("\"wake\":true") != std::string::npos);
    }
    for (const std::string& line : linesWith(log, {adaReads})) {
        CHECK(line.find("\"kind\":\"settings\"") == std::string::npos && line.find("Please continue") == std::string::npos);
    }
    // bo's whole input, as its launcher copied it: the adopted driver's prompt once, its wake's send carrying the
    // sub-agent's result, and no settings line or "please continue".
    const std::string boInput = readFile(state + "/input");
    const std::string boPid = std::to_string(boDriver) + " ";
    const std::vector<std::string> boSends = linesWith(boInput, {boPid, "\"kind\":\"send\""});
    std::printf("bo's driver %d read %zu sends\n", static_cast<int>(boDriver), boSends.size());
    CHECK(boSends.size() == 2);
    if (boSends.size() == 2) {
        CHECK(boSends[0].find("\"prompt\":\"go") != std::string::npos && boSends[0].find("\"wake\":true") == std::string::npos);
        CHECK(boSends[1].find("\"wake\":true") != std::string::npos && boSends[1].find(agentResult) != std::string::npos &&
              boSends[1].find(agentPath) != std::string::npos);
    }
    CHECK(linesWith(boInput, {"\"kind\":\"settings\""}).empty() && boInput.find("Please continue") == std::string::npos);
    CHECK(log.find("Please continue") == std::string::npos && log.find("turn cut short") == std::string::npos);
    // The person's entries are the prompts the test sent, and nothing was shown.
    CHECK(persons("ada") == std::vector<std::string>{"go"} && persons("bo") == std::vector<std::string>{"go"});
    CHECK(notices("ada") == 0 && notices("bo") == 0);

    if (refused) {
        // Nothing was cut and nothing changed: the same server, of the first build, serving after the AIs went idle,
        // with the same drivers.
        server::ServerSeen still;
        CHECK(control->status(&still).is_ok() && still.serving && !still.draining && still.build == hashA &&
              still.pid == pid);
        server::install::Processes end;
        CHECK(control->processes(&end, &known, &why));
        CHECK(end.drivers.count(sid("ada")) == 1 && end.drivers.at(sid("ada")) == adaDriver);
        CHECK(end.drivers.count(sid("bo")) == 1 && end.drivers.at(sid("bo")) == boDriver);
        CHECK(readFile(dir + "/server.log").find("swapped from") == std::string::npos);
        mark("checked");
        std::printf("%s: %s\n", name, failures == 0 ? "ok" : "FAILED");
        return failures == 0 ? 0 : 1;
    }

    // bo's adopted driver, idle, retired at idle; ada's kept (a Claude driver is never retired).
    const std::string boRetired = "driver " + std::to_string(boDriver) + " retired at idle: it runs build " + hashA +
                                  ", the server " + hashB;
    CHECK(waitFor([&] { return readFile(dir + "/server.log").find(boRetired) != std::string::npos; }, kStallSeconds));
    server::install::Processes retired;
    CHECK(waitFor([&] {
        return control->processes(&retired, &known, &why) && retired.drivers.count(sid("bo")) == 0;
    }, kStallSeconds));
    CHECK(retired.drivers.count(sid("ada")) == 1 && retired.drivers.at(sid("ada")) == adaDriver);
    CHECK(readFile(dir + "/server.log").find("driver " + std::to_string(adaDriver) + " retired") == std::string::npos);
    const CommandResult listed = runCommand(Command{binary, {"stale", "--dir", dir}, "nexus-server stale"}, 30);
    std::printf("nexus-server stale: %s", listed.out.c_str());
    CHECK(linesWith(listed.out, {" ada (claude): driver " + std::to_string(adaDriver),
                                 "kept: its harness runs work between turns its driver does not report"}).size() == 1);
    CHECK(linesWith(listed.out, {" bo (codex)"}).empty());

    // The next prompt to each: bo's on a fresh driver started from the second build's bin/, ada's on her adopted one.
    link.send(act(sync::ActionKind::Send, sid("bo"), "again"));
    link.send(act(sync::ActionKind::Send, sid("ada"), "again"));
    CHECK(until([&] {
        return count(text("bo"), boReply) == 3 && text("ada") == words + "woke-ada again-ada " && idle("ada") && idle("bo");
    }));
    server::install::Processes fresh;
    CHECK(control->processes(&fresh, &known, &why));
    CHECK(fresh.pid == pid && fresh.drivers.count(sid("ada")) == 1 && fresh.drivers.at(sid("ada")) == adaDriver);
    CHECK(fresh.drivers.count(sid("bo")) == 1 && fresh.drivers.at(sid("bo")) != boDriver);
    if (fresh.drivers.count(sid("bo")) == 1) {
        const pid_t boFresh = fresh.drivers.at(sid("bo"));
        const std::string starts = readFile(state + "/starts");
        std::printf("bo's driver starts:\n%s", starts.c_str());
        const std::string launcherA = "/builds/" + hashA + "/bin/swap_rpc_driver.py ";
        const std::string launcherB = "/builds/" + hashB + "/bin/swap_rpc_driver.py ";
        CHECK(linesWith(starts, {"start " + std::to_string(boDriver) + " ", launcherA}).size() == 1);
        const std::vector<std::string> freshStart = linesWith(starts, {"start " + std::to_string(boFresh) + " "});
        CHECK(freshStart.size() == 1 && freshStart[0].find(launcherB) != std::string::npos &&
              freshStart[0].find("--check") == std::string::npos);
        const std::vector<std::string> freshSends =
            linesWith(readFile(state + "/input"), {std::to_string(boFresh) + " ", "\"kind\":\"send\""});
        // The fresh driver's first send is "again", opened (once) by what became of the retired driver's background
        // work when it ran any (Supervisor::noteEndedWork; docs/coming-back.md).
        if (freshSends.size() == 1) std::printf("bo's first send on the fresh driver: %s\n", freshSends[0].c_str());
        CHECK(freshSends.size() == 1 &&
              (freshSends[0].find("\"prompt\":\"again") != std::string::npos ||
               (freshSends[0].find("\"prompt\":\"[nexus: notice ended-work-") !=
                    std::string::npos && freshSends[0].find("again\"") != std::string::npos)));
    }
    const std::string sentAgain = readFile(sentAda);
    CHECK(count(sentAgain, "send ") == 3 && count(sentAgain, "\ngo\n") == 1 && count(sentAgain, "\nagain\n") == 1);
    const std::string finalLog = readFile(dir + "/server.log");
    if (swapped != std::string::npos) {
        const std::vector<std::string> readAfter = linesWith(finalLog.substr(swapped), {adaReads});
        CHECK(readAfter.size() == 2);
        for (const std::string& line : readAfter) CHECK(line.find("\"kind\":\"send\"") != std::string::npos);
    }
    CHECK(finalLog.find("Please continue") == std::string::npos && finalLog.find("turn cut short") == std::string::npos);
    CHECK((persons("ada") == std::vector<std::string>{"go", "again"}) && (persons("bo") == std::vector<std::string>{"go", "again"}));
    CHECK(notices("ada") == 0 && notices("bo") == 0);
    mark("checked");
    std::printf("%s: %s\n", name, failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}

// ---- ui_bundle ----

// The client UI bundle from the server (sync/ui_bundle.h, docs/ui-configuration.md "The UI comes from the server"),
// through the real server and link: the bundle applied on the server's machine (its HOME's
// .nexus/client/policy.bundle.json) reaches a window whose Hello says another stamp, and not one whose Hello says the
// same, nor one that does not say it takes bundles (an older window); a deploy reaches every window that takes it,
// the one that was in step too; and a deploy back to that window's Hello's stamp reaches it as well (sticky,
// models/UiBundle.tla). The window's own check and write are client_bundle_unit's.
int uiBundle(const std::string& binary, const std::string& dir) {
    Server server(binary, dir);
    CHECK(::mkdir(dir.c_str(), 0700) == 0);
    const std::string clientHome = dir + "/home/.nexus/client";
    std::error_code ec;
    std::filesystem::create_directories(clientHome, ec);
    const std::string bundlePath = clientHome + "/policy.bundle.json";
    const std::string a = "{\"version\":1,\"side\":\"client\",\"sources\":{},\"config\":{\"a\":1}}";
    const std::string b = "{\"version\":1,\"side\":\"client\",\"sources\":{},\"config\":{\"b\":22}}";
    CHECK(writeFile(bundlePath, a));

    // Three windows: one with no bundle of its own, one in step with the server, one from before bundles.
    std::vector<std::unique_ptr<Window>> made;
    const auto open = [&](std::optional<std::string> stamp) -> Window* {
        link::Bootstrap boot = server.bootstrap("localhost");
        boot.uiBundle = std::move(stamp);
        link::Connect connect;
        std::string why;
        if (!link::bootstrap(boot, runCommand, &connect, &why)) {
            std::fprintf(stderr, "link_e2e: %s\n", why.c_str());
            return nullptr;
        }
        made.push_back(std::make_unique<Window>());
        made.back()->session = std::make_unique<link::ClientSession>(connect.key, "127.0.0.1", connect.port);
        return made.back().get();
    };
    Window* bare = open(std::string());
    Window* inStep = open(sync::uiBundleStamp(a));
    Window* older = open(std::nullopt);
    if (bare == nullptr || inStep == nullptr || older == nullptr) return 1;
    std::vector<Window*> windows{bare, inStep, older};
    const auto progress = [&] {
        std::uint64_t n = 0;
        for (Window* w : windows) n = n * 1000003 + w->session->stateNum();
        return n;
    };
    const auto settle = [&](const std::function<bool()>& done) {
        return whileProgressing(done, progress, [&] { step(windows, nullptr, 50); });
    };
    const auto holds = [](Window* w, const std::string& bytes) {
        const sync::UiBundleRef& got = w->session->state().uiBundle();
        return got != nullptr && got->bytes == bytes && got->stamp == sync::uiBundleStamp(bytes);
    };
    const auto none = [](Window* w) { return w->session->state().uiBundle() == nullptr; };

    // Linked: the bare window is sent the server's bundle; the one in step and the older one are sent none.
    CHECK(settle([&] {
        return holds(bare, a) && inStep->session->stateNum() > 0 && older->session->stateNum() > 0;
    }));
    CHECK(none(inStep));
    CHECK(none(older));

    // A deploy (another size, so the server sees the file change at once): every window that takes it gets it.
    CHECK(writeFile(bundlePath, b));
    CHECK(settle([&] { return holds(bare, b) && holds(inStep, b); }));
    CHECK(none(older));

    // A deploy back to what the window in step said in its Hello: it reaches that window too.
    CHECK(writeFile(bundlePath, a));
    CHECK(settle([&] { return holds(bare, a) && holds(inStep, a); }));
    CHECK(none(older));
    for (Window* w : windows) w->session.reset();
    return failures == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc >= 4 && std::strcmp(argv[2], "stop") == 0) {
        int status = 0;
        for (int i = 3; i < argc; ++i)
            status |= stopIn(argv[1], argv[i]) ? 0 : 1;
        return status;
    }
    if (argc == 6 && std::strcmp(argv[3], "roundtrip") == 0)
        return roundtrip(argv[1], argv[2], argv[4], argv[5]);
    if (argc == 4 && std::strcmp(argv[3], "outage") == 0)
        return outage(argv[1], argv[2]);
    if (argc == 4 && std::strcmp(argv[3], "silent_window") == 0)
        return silentWindow(argv[1], argv[2]);
    if (argc == 6 && std::strcmp(argv[3], "soak") == 0)
        return soak(argv[1], argv[2], std::atoi(argv[4]), std::atoi(argv[5]));
    if (argc == 4 && std::strcmp(argv[3], "older_server") == 0)
        return olderServer(argv[1], argv[2]);
    if (argc == 4 && std::strcmp(argv[3], "restart") == 0)
        return restart(argv[1], argv[2]);
    if (argc == 5 && std::strcmp(argv[3], "flush") == 0)
        return flush(argv[1], argv[2], argv[4], false);
    if (argc == 5 && std::strcmp(argv[3], "flush-writer") == 0)
        return flush(argv[1], argv[2], argv[4], true);
    if (argc == 5 && std::strcmp(argv[3], "secret") == 0) {
        return secret(argv[1], argv[2], argv[4]);
    }
    if (argc == 5 && std::strcmp(argv[3], "ais") == 0) {
        return aisFromServer(argv[1], argv[2], argv[4]);
    }
    if ((argc == 5 || argc == 6) && std::strcmp(argv[3], "signin") == 0) {
        return signin(argv[1], argv[2], argv[4], argc == 6 && std::strcmp(argv[5], "leaky") == 0);
    }
    if (argc == 5 && std::strcmp(argv[3], "verified-claude") == 0) {
        return verifiedClaude(argv[1], argv[2], argv[4]);
    }
    if (argc == 8 && std::strcmp(argv[3], "helper-signin") == 0) {
        return helperSignIn(argv[1], argv[2], argv[4], argv[5], argv[6], argv[7]);
    }
    if (argc == 6 && std::strcmp(argv[3], "account-switch") == 0) {
        return accountSwitch(argv[1], argv[2], argv[4], argv[5]);
    }
    if (argc == 4 && std::strcmp(argv[3], "ui_bundle") == 0) {
        return uiBundle(argv[1], argv[2]);
    }
    if (argc == 4 && std::strcmp(argv[3], "takeover") == 0) {
        return takeover(argv[1], argv[2]);
    }
    if (argc == 5 && std::strcmp(argv[3], "install_swap") == 0) {
        return installSwap(argv[1], argv[2], argv[4], false);
    }
    if (argc == 5 && std::strcmp(argv[3], "install_swap_idle") == 0) {
        return installSwap(argv[1], argv[2], argv[4], false, false, true);
    }
    if (argc == 5 && std::strcmp(argv[3], "install_rollback_supervised") == 0) {
        return installSwap(argv[1], argv[2], argv[4], false, false, true, true);
    }
    if (argc == 5 && std::strcmp(argv[3], "install_stale_supervisor") == 0) {
        return installSwap(argv[1], argv[2], argv[4], true);
    }
    if (argc == 5 && std::strcmp(argv[3], "install_interrupt") == 0) {
        return installSwap(argv[1], argv[2], argv[4], false, true);
    }
    if (argc == 8 && (std::strcmp(argv[3], "swap_keeps_work") == 0 || std::strcmp(argv[3], "swap_refused_keeps_work") == 0)) {
        return swapKeepsWork(argv[1], argv[2], argv[4], argv[5], argv[6], argv[7],
                             std::strcmp(argv[3], "swap_refused_keeps_work") == 0);
    }
    std::fprintf(stderr, "usage: link_e2e <nexus-server> <dir> roundtrip <host> <nexus-fake-driver> | outage | "
                         "soak <clients> <prompts> | restart | older_server | flush <nexus-fake-driver> | flush-writer <nexus-fake-driver> |\n"
                         "       secret <nexus-fake-driver> | AIs <nexus-fake-driver> | "
                         "ui_bundle | signin <fake claude> [leaky] | helper-signin <python> <fixture> <provider> <fake vendor> | verified-claude <fake claude> | account-switch <fake claude> <fake driver> | takeover |\n"
                         "       install_swap <nexus-fake-driver> | install_swap_idle <nexus-fake-driver> |\n"
                         "       install_stale_supervisor <nexus-fake-driver> | install_rollback_supervised <nexus-fake-driver> |\n"
                         "       install_interrupt <nexus-fake-driver> |\n"
                         "       swap_keeps_work | swap_refused_keeps_work <nexus-fake-driver> <python> <drivers/rpc> "
                         "<swap_rpc_driver.py>\n"
                         "       link_e2e <nexus-server> stop <dir>...\n");
    return 2;
}
