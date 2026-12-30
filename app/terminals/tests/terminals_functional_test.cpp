// The server's terminals for real: login shells on real pseudoterminals, on the terminals' own thread, seen and typed
// into by a window's end of the link in memory. v1.0.80's tests/server/terminals_functional.cpp, its groups carried.
// Functional: real processes and real time, each wait bounded; each group works in a directory of its own.
//
//   create   a shell starts in the directory asked for (else the home directory), takes input, shows its output
//   modes    a program's input modes reach the view; the emulator's answers to its queries go back to it (Prax only)
//   resize   the pseudoterminal and the screen take a new size, which the program sees
//   exit     a shell that exits or is killed is shown ended, never silently, with what it wrote last
//   close    a close ends a running shell and takes the terminal away; one that ignores the hang-up is killed
//   env      the shell's environment holds no NEXUS_ variable, and TERM is xterm-256color
//   relink   a shell keeps running with no link, and a window that links again finds it as it left it
//   flood    a shell that writes without end leaves the others and the window's keys alone
//   paste    a paste to a program that does not read yet waits for it, at most 1 MiB of it
//   stop     the server's end ends every shell
//   asks     a program that asks the emulator and never reads the answers (Prax only)
//   ssh      the title of a terminal whose shell runs ssh is where that goes (Prax only)
//   late     the end of a shell is told with a report that still waits
//   held     a terminals' thread the system holds does not hold the server's end
//   none     a server with no emulator, or whose shell is missing, says so in the terminal
//
//   app_terminals_functional_test <group>
#include "core/platform/platform.h"
#include "terminal_link.h"
#include "terminal_runner.h"

#if defined(NEXUS_TERMINAL_VTERM)
#include "vterm/vterm_module.h"
#endif

#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::terminals;
namespace sync_ns = nexus::app::sync;
using Clock = std::chrono::steady_clock;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// Where the build has no Prax: the text a program wrote, by line, its escape sequences left out.
class PlainScreen final : public TerminalScreen {
public:
    PlainScreen(std::uint32_t columns, std::uint32_t rows) : columns_(columns), rows_(rows), lines_(1) {}
    void write(const char* data, std::size_t size) override {
        for (std::size_t i = 0; i < size; ++i) {
            const char c = data[i];
            if (escape_ == 1) { escape_ = c == '[' ? 2 : c == ']' ? 3 : 0; continue; }
            if (escape_ == 2) { if (c >= 0x40 && c <= 0x7e) escape_ = 0; continue; }
            if (escape_ == 3) { if (c == 7) escape_ = 0; continue; }
            if (c == 27) escape_ = 1;
            else if (c == '\n') lines_.emplace_back();
            else if (static_cast<unsigned char>(c) >= 0x20) lines_.back() += c;
        }
        while (lines_.size() > rows_) lines_.erase(lines_.begin());
        ++revision_;
    }
    void resize(std::uint32_t columns, std::uint32_t rows) override { columns_ = columns; rows_ = rows; ++revision_; }
    void take_answer(std::string&) override {}
    std::uint64_t revision() const override { return revision_; }
    Extent extent() const override { return {columns_, rows_}; }
    Cursor cursor() const override { return {}; }
    std::string title() const override { return {}; }
    std::uint64_t row_revision(std::uint32_t) const override { return revision_; }
    std::string row(std::uint32_t row) const override { return row < lines_.size() ? lines_[row] : std::string(); }

private:
    std::uint32_t columns_, rows_;
    std::vector<std::string> lines_;
    int escape_ = 0;
    std::uint64_t revision_ = 1;
};

ScreenFactory screens() {
#if defined(NEXUS_TERMINAL_VTERM)
    return vterm_screens();
#else
    return [](std::uint32_t c, std::uint32_t r, std::string&) { return std::make_unique<PlainScreen>(c, r); };
#endif
}

std::string work;

ShellLaunch shell() {
    ShellLaunch s = login_shell(nexus::core::platform::environment_entries());
    // A plain sh with no profile, so that the test does not depend on the machine's startup files; the environment
    // and the rest are the login shell's.
    s.program = "/bin/sh";
    s.arguments = {};
    s.home = work;
    s.environment.push_back("PS1=$ ");
    s.environment.push_back("ENV=/dev/null");
    return s;
}

std::string text_of(const TerminalView& v) {
    std::string out;
    for (const auto& l : v.lines) out += *l + "\n";
    return out;
}

struct Rig {
    TerminalCentre centre;
    sync_ns::MemoryChannelPair pair;
    std::unique_ptr<TerminalServerLink> server;
    TerminalWindowLink window;

    explicit Rig(std::function<ShellLaunch()> launch = shell, ScreenFactory factory = screens())
        : centre(1, [launch, factory] { return std::make_unique<TerminalRunner>(launch, factory); },
                 [this] { return now_ms; }),
          server(std::make_unique<TerminalServerLink>(centre, pair.server_side(), true)), window(pair.window_side()) {}

    void step() {
        window.tick();
        server->tick();
        window.tick();
    }
    TerminalRef find(TerminalId id) {
        for (const TerminalRef& v : window.terminals()) {
            if (v->id == id) return v;
        }
        return nullptr;
    }
    // Steps both ends until `done`, or 10 s pass; the wait is on the runner's own descriptor, as the engine's loop's is.
    bool until(const std::function<bool()>& done) {
        const auto end = Clock::now() + std::chrono::seconds(10);
        for (;;) {
            step();
            if (done()) return true;
            if (Clock::now() >= end) return false;
            pollfd p{centre.ready_fd(), POLLIN, 0};
            (void)::poll(&p, p.fd >= 0 ? 1 : 0, 20);
        }
    }
    bool shows(TerminalId id, const std::string& text) {
        const bool ok = until([&] {
            const auto v = find(id);
            return v && text_of(*v).find(text) != std::string::npos;
        });
        if (!ok) {
            const auto v = find(id);
            std::fprintf(stderr, "no '%s'; the screen:\n%s", text.c_str(), v ? text_of(*v).c_str() : "(none)\n");
        }
        return ok;
    }
    TerminalId open(const std::string& dir = {}) {
        const std::string opener = "tab-" + std::to_string(++opened);
        window.create(opener, dir, 200, 10);
        TerminalId id = 0;
        CHECK(until([&] {
            for (const TerminalRef& v : window.terminals()) {
                if (v->opener == opener) id = v->id;
            }
            return id != 0;
        }));
        return id;
    }
    int opened = 0;
    std::uint64_t now_ms = 0;
};

int pid_in(const std::string& file) {
    int pid = 0;
    std::ifstream(file) >> pid;
    return pid;
}

bool gone(int pid) {
    const auto end = Clock::now() + std::chrono::seconds(8);
    while (Clock::now() < end) {
        if (pid > 0 && ::kill(pid, 0) != 0) return true;
        ::usleep(10 * 1000);
    }
    return false;
}

// Each marker a test waits for is computed by the shell ($((6*7))), so the echo of the typed line never matches.

void test_create() {
    Rig r;
    const TerminalId id = r.open(work);
    r.window.input(id, "echo hi-$((40+2)); pwd\r");
    CHECK(r.shows(id, "hi-42"));
    CHECK(r.shows(id, work + "\n"));
    const auto v = r.find(id);
    CHECK(v && v->ended.empty() && v->columns == 200 && v->rows == 10 && v->lines.size() == 10);
    // One that cannot be entered, and one that is none: the home directory.
    CHECK(::mkdir((work + "/shut").c_str(), 0600) == 0);
    if (::geteuid() != 0) {
        const TerminalId shut = r.open(work + "/shut");
        r.window.input(shut, "pwd; echo shut-$((6*7))\r");
        CHECK(r.shows(shut, "shut-42") && r.shows(shut, work + "\n"));
    }
    ::rmdir((work + "/shut").c_str());
    const TerminalId other = r.open(work + "/no-such-dir");
    r.window.input(other, "pwd; echo home-$((6*7))\r");
    CHECK(r.shows(other, "home-42") && r.shows(other, work + "\n"));
}

void test_modes() {
#if defined(NEXUS_TERMINAL_VTERM)
    Rig r;
    const TerminalId id = r.open();
    r.window.input(id, "printf '\\033[?1h\\033[?2004h\\033]2;a title\\007'; stty -echo raw; printf '\\033[6n';"
                       " dd bs=1 count=6 2>/dev/null | od -c | head -1; stty sane; echo done-$((6*7))\r");
    CHECK(r.shows(id, "done-42"));
    const auto v = r.find(id);
    CHECK(v && v->modes == "1,2004" && v->title == "a title");
    CHECK(r.shows(id, "033   ["));      // the cursor report reached the program
#endif
}

void test_resize() {
    Rig r;
    const TerminalId id = r.open();
    r.window.resize(id, 91, 17);
    r.window.input(id, "stty size\r");
    CHECK(r.shows(id, "17 91"));
    const auto v = r.find(id);
    CHECK(v && v->columns == 91 && v->rows == 17 && v->lines.size() == 17);
}

void test_exit() {
    Rig r;
    const TerminalId id = r.open();
    r.window.input(id, "printf 'last-%s' $((6*7)); exit 3\r");
    CHECK(r.until([&] { const auto v = r.find(id); return v && !v->ended.empty(); }));
    auto v = r.find(id);
    // What it wrote just before it ended is on the screen its end is told with.
    CHECK(v->ended == "exit 3" && text_of(*v).find("last-42") != std::string::npos);
    r.window.input(id, "echo no\r");
    std::vector<TerminalRefusal> refused;
    CHECK(r.until([&] { refused = r.window.take_refusals(); return !refused.empty(); }));
    CHECK(refused.size() == 1 && refused[0].why == kShellEnded);
    CHECK(r.find(id) != nullptr);       // it stays until closed
    r.window.close(id);
    CHECK(r.until([&] { return r.find(id) == nullptr; }));
    const TerminalId killed = r.open();
    r.window.input(killed, "kill -9 $$\r");
    CHECK(r.until([&] { const auto k = r.find(killed); return k && k->ended == "signal 9"; }));
}

void test_close() {
    Rig r;
    const TerminalId id = r.open();
    r.window.input(id, "echo $$ > " + work + "/pid; echo written-$((6*7))\r");
    CHECK(r.shows(id, "written-42"));
    r.window.close(id);
    CHECK(r.until([&] { return r.find(id) == nullptr; }));
    CHECK(gone(pid_in(work + "/pid")));
    r.window.input(id, "x");
    std::vector<TerminalRefusal> refused;
    CHECK(r.until([&] { refused = r.window.take_refusals(); return !refused.empty(); }));
    CHECK(refused[0].why == kNoTerminal);
    // Kept: its shell runs on, unseen, and comes back with what it did meanwhile; then its time passes.
    const TerminalId kept = r.open();
    r.window.input(kept, "echo $$ > " + work + "/pid; sleep 0.2; echo meanwhile-$((6*7))\r");
    r.window.close(kept, 600, 16);
    CHECK(r.until([&] { return r.window.unanswered() == 0 && r.find(kept) == nullptr; }));
    r.window.reopen("back");
    CHECK(r.shows(kept, "meanwhile-42") && r.find(kept)->opener == "back");
    r.window.close(kept, 600, 16);
    CHECK(r.until([&] { return r.window.unanswered() == 0 && r.find(kept) == nullptr; }));
    CHECK(::kill(pid_in(work + "/pid"), 0) == 0);
    r.now_ms = 600000;
    r.step();
    CHECK(gone(pid_in(work + "/pid")));
    // One that ignores the hang-up and the request to end is killed.
    const TerminalId stubborn = r.open();
    r.window.input(stubborn, "trap '' HUP TERM; echo $$ > " + work + "/stubborn; echo stubborn-$((40+2)); sleep 60\r");
    CHECK(r.shows(stubborn, "stubborn-42"));
    r.window.close(stubborn);
    CHECK(r.until([&] { return r.window.unanswered() == 0; }));
    CHECK(gone(pid_in(work + "/stubborn")));
}

void test_env() {
    ::setenv("NEXUS_TEST_SECRET", "must-not-reach-a-shell", 1);
    Rig r;
    const TerminalId id = r.open();
    r.window.input(id, "echo \"[$NEXUS_TEST_SECRET][$TERM][$COLORTERM]\"; env | grep -c NEXUS_\r");
    CHECK(r.shows(id, "[][xterm-256color][truecolor]"));
    CHECK(text_of(*r.find(id)).find("must-not-reach") == std::string::npos);
    const ShellLaunch s = login_shell({"SHELL=/bin/zsh", "HOME=/home/pat", "TERM=dumb", "NEXUS_X=1", "A=b"});
    CHECK(s.program == "/bin/zsh" && s.arguments == std::vector<std::string>{"-l"} && s.home == "/home/pat");
    CHECK((s.environment == std::vector<std::string>{"SHELL=/bin/zsh", "HOME=/home/pat", "A=b", "TERM=xterm-256color",
                                                     "COLORTERM=truecolor"}));
    CHECK(login_shell({"SHELL=relative"}).program[0] == '/');
}

void test_relink() {
    Rig r;
    const TerminalId id = r.open();
    r.window.input(id, "echo before-$((6*7))\r");
    CHECK(r.shows(id, "before-42"));
    r.window.input(id, "sleep 0.3; echo while-$((6*7)) > " + work + "/while; echo away-$((6*7))\r");
    r.step();
    r.pair.set_outage(true);
    r.pair.drop_channel_queues(kChannelTerminals);
    r.server.reset();
    const auto end = Clock::now() + std::chrono::seconds(10);
    while (::access((work + "/while").c_str(), F_OK) != 0 && Clock::now() < end) ::usleep(10 * 1000);
    r.pair.set_outage(false);
    r.server = std::make_unique<TerminalServerLink>(r.centre, r.pair.server_side(), true);
    r.window.link_up();
    CHECK(r.shows(id, "away-42") && r.shows(id, "before-42"));
    r.window.input(id, "echo after-$((6*7))\r");
    CHECK(r.shows(id, "after-42"));
#if defined(NEXUS_TERMINAL_VTERM)
    // And the lines that left its ten rows, both seen as they went and on a new link.
    // An empty line first: the shell may print its prompt only after this is typed, and the first row stood behind it.
    r.window.input(id, "echo; i=0; while [ $i -lt 3000 ]; do echo row-$i; i=$((i+1)); done; echo all-$((6*7))\r");
    CHECK(r.shows(id, "all-42"));
    const auto holds = [&] {
        const auto v = r.find(id);
        if (!v || !v->history) return false;
        int next = 0;
        for (const auto& line : *v->history) next += *line == "row-" + std::to_string(next);
        return next > 2980;
    };
    CHECK(r.until(holds));
    r.server = std::make_unique<TerminalServerLink>(r.centre, r.pair.server_side(), true);
    r.window.link_up();
    CHECK(r.until([&] { return r.window.current(); }) && holds());
#endif
}

void test_flood() {
    Rig r;
    const TerminalId loud = r.open(), quiet = r.open();
    r.window.input(loud, "while :; do echo yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy; done\r");
    CHECK(r.shows(loud, "\nyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy\nyyyy"));
    r.window.input(quiet, "echo quiet-$((6*7))\r");
    CHECK(r.shows(quiet, "quiet-42"));
    r.window.input(loud, "\x03");
    r.window.input(loud, "echo stopped-$((6*7))\r");
    CHECK(r.shows(loud, "stopped-42"));
}

void test_paste() {
    // As much as may wait is there, whole.
    {
        Rig r;
        const TerminalId id = r.open();
        r.window.input(id, "stty -echo raw; : > " + work + "/asked; while [ ! -e " + work + "/while ]; do sleep 0.05; done;"
                           " last=$(head -c 1000001 | tail -c 1); stty sane; echo last-$last-$((6*7))\r");
        CHECK(r.until([&] { return ::access((work + "/asked").c_str(), F_OK) == 0; }));
        r.window.input(id, std::string(1000000, 'x') + "Y");
        CHECK(r.until([&] { return r.window.unanswered() == 0; }));
        std::ofstream(work + "/while") << "read";
        CHECK(r.shows(id, "last-Y-42"));
    }
    // Of more, what is past the limit is refused: what is typed later comes after no more than that.
    Rig r;
    const TerminalId id = r.open();
    r.window.input(id, "stty -echo raw; : > " + work + "/asked2; while [ ! -e " + work + "/while2 ]; do sleep 0.05; done;"
                       " head -c 1000000 > /dev/null; echo read-$((6*7)); last=$(head -c 300000 | tail -c 1);"
                       " echo last-$last-$((6*7)); cat > /dev/null\r");     // what is left of it is not echoed over that
    CHECK(r.until([&] { return ::access((work + "/asked2").c_str(), F_OK) == 0; }));
    r.window.input(id, std::string(2500000, 'x'));
    r.window.resize(id, 190, 10);       // told of once every piece before it was taken or refused
    CHECK(r.until([&] { const auto v = r.find(id); return v && v->columns == 190; }));
    std::ofstream(work + "/while2") << "read";
    CHECK(r.shows(id, "read-42"));
    r.window.input(id, std::string(400000, 'Z'));
    CHECK(r.shows(id, "last-Z-42"));
}

void test_stop() {
    int pid = 0;
    {
        Rig r;
        const TerminalId id = r.open();
        r.window.input(id, "trap '' HUP; echo $$ > " + work + "/stop; echo ready-$((6*7))\r");
        CHECK(r.shows(id, "ready-42"));
        pid = pid_in(work + "/stop");
    }
    CHECK(gone(pid));       // one that ignores the hang-up is killed, and reaped behind the runner
}

// A shell's end is in the report that waits, though the loop has not taken it: a reopen read next must know.
void test_late() {
    TerminalRunner runner([] {
        ShellLaunch s = shell();
        s.arguments = {"-c", "echo $$ > " + work + "/pid; echo first; sleep 0.3; exit 3"};
        return s;
    }, screens());
    TerminalEffect e;
    e.kind = TerminalEffect::Kind::Spawn;
    e.id = 1;
    e.columns = 40;
    e.rows = 5;
    runner.post(std::move(e));
    const auto end = Clock::now() + std::chrono::seconds(10);
    pollfd p{runner.ready_fd(), POLLIN, 0};
    CHECK(::poll(&p, 1, 10000) == 1);       // the first report waits, and is left
    long pid = 0;
    while (pid == 0 && Clock::now() < end) {
        std::ifstream(work + "/pid") >> pid;
        ::usleep(10000);
    }
    CHECK(pid > 0);
    while (::kill(static_cast<pid_t>(pid), 0) == 0 && Clock::now() < end) ::usleep(10000);
    ::usleep(200000);                       // reaped: its end is told in the same round
    TerminalReport report;
    CHECK(runner.pull(report) && report.ended.size() == 1 && report.ended[0].second == "exit 3");
}

// A program that asks and asks, and never reads the answers: they are not kept without end, and keys still reach it.
void test_asks() {
#if defined(NEXUS_TERMINAL_VTERM)
    Rig r;
    const TerminalId id = r.open();
    r.window.input(id, "stty -echo raw; i=0; while [ $i -lt 15000 ]; do printf '\\033[6n\\033[c'; i=$((i+1)); done;"
                       " sleep 0.3; stty sane; : > " + work + "/asked; read x; echo got-$((6*7))\r");
    // A file, not a line: the answers it did not read are echoed next, and may scroll any line away.
    CHECK(r.until([&] { return ::access((work + "/asked").c_str(), F_OK) == 0; }));
    r.window.input(id, "\x15\r");      // ends the line the kept answers began
    CHECK(r.shows(id, "got-42"));
    r.window.input(id, "echo still-$((6*7))\r");
    CHECK(r.shows(id, "still-42"));
#endif
}

// A thread the system holds does not hold the server's end.
void test_held() {
    std::atomic<bool> release{false};
    const auto began = Clock::now();
    {
        Rig r([&release] {
            while (!release) ::usleep(10 * 1000);
            return shell();
        });
        r.window.create("tab", "", 80, 24);
        for (int i = 0; i < 5; ++i) r.step();
    }
    const auto took = Clock::now() - began;
    CHECK(took >= TerminalRunner::kStopWait && took < std::chrono::seconds(3));
    release = true;
    ::usleep(300 * 1000);       // the thread ends by itself before what it reads here goes
}

void test_none() {
    Rig r(shell, [](std::uint32_t, std::uint32_t, std::string& why) {
        why = "no-emulator";
        return std::unique_ptr<TerminalScreen>();
    });
    TerminalId id = r.open();
    CHECK(r.until([&] { return r.find(id)->ended == "failed no-emulator"; }));
    r.window.resize(id, 40, 5);
    CHECK(r.until([&] { const auto v = r.find(id); return v && v->rows == 5 && v->lines.size() == 5; }));
    r.window.close(id);
    CHECK(r.until([&] { return r.window.terminals().empty(); }));
    Rig m([] { ShellLaunch s = shell(); s.program = "/no/such/shell"; return s; });
    id = m.open();
    CHECK(m.until([&] { return m.find(id)->ended.rfind("failed ", 0) == 0; }));
}

// While ssh runs in the foreground the title is where it goes, whatever is set beyond; then the shell's own again. The
// ssh is a shell by that name, given a command and a destination.
void test_ssh() {
    Rig r([] {
        ShellLaunch s = shell();
        s.machines = {{"host-a", "100.64.0.2"}};
        return s;
    });
    const auto titled = [&](TerminalId id, const std::string& title) {
        const bool ok = r.until([&] { const auto v = r.find(id); return v && v->title == title; });
        if (!ok) std::fprintf(stderr, "no title '%s' but '%s'\n", title.c_str(), r.find(id) ? r.find(id)->title.c_str() : "");
        return ok;
    };
    const auto title = [](const std::string& t) { return "printf '\\033]2;" + t + "\\007'"; };
    CHECK(::symlink("/bin/sh", (work + "/ssh").c_str()) == 0);
    const TerminalId id = r.open();
    CHECK(titled(id, "sh"));        // the shell's name, until something sets one
    r.window.input(id, title("own") + "\r");
    CHECK(titled(id, "own"));
    r.window.input(id, work + "/ssh -c \"" + title("beyond") + "; read x; " + title("left") + "\" nova@space.example\r");
    CHECK(titled(id, "space.example"));
    r.window.input(id, "\r");
    CHECK(titled(id, "own"));
    r.window.input(id, work + "/ssh -c 'read x' nova@100.64.0.2\r");
    CHECK(titled(id, "host-a"));       // a machine of the fleet, by its name
    r.window.input(id, "\r");
    CHECK(titled(id, "own"));
    r.window.input(id, "sleep 0.7; " + title("later") + "\r");
    CHECK(titled(id, "later"));
    // Where it works, by the process, and by its own word before that.
    const auto in = [&](TerminalId of, const std::string& directory) {
        return r.until([&] { const auto v = r.find(of); return v && v->directory == directory; });
    };
    CHECK(in(id, work));
    r.window.input(id, "cd /\r");
    CHECK(in(id, "/"));
    r.window.input(id, "printf '\\033]7;file://%s/said%%20so\\007' \"$(hostname)\"\r");
    CHECK(in(id, "/said so"));
    // A shell that ends with its ssh still in front has its own title again.
    r.window.input(id, work + "/ssh -c 'echo $PPID > " + work + "/pid; read x' nova@space\r");
    CHECK(titled(id, "space"));
    long pid = 0;
    CHECK(r.until([&] { std::ifstream(work + "/pid") >> pid; return pid > 1; }));
    CHECK(::kill(static_cast<pid_t>(pid), SIGKILL) == 0);
    CHECK(r.until([&] { const auto v = r.find(id); return v && !v->ended.empty(); }));
    CHECK(titled(id, "later"));
    // A title that comes from what a shell left behind, after its own end.
    const TerminalId left = r.open();
    r.window.input(left, "(sleep 0.5; " + title("behind") + "; sleep 0.5) & exit\r");
    CHECK(r.until([&] { const auto v = r.find(left); return v && !v->ended.empty(); }));
#if defined(__linux__)
    CHECK(titled(left, "behind"));     // elsewhere the terminal ends with its shell
#endif
    const TerminalId next = r.open();
    r.window.input(next, "echo still-$((6*7))\r");
    CHECK(r.shows(next, "still-42"));
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<std::string, void (*)()>> groups = {
        {"create", test_create}, {"modes", test_modes}, {"resize", test_resize}, {"exit", test_exit},
        {"close", test_close}, {"env", test_env}, {"relink", test_relink}, {"flood", test_flood},
        {"paste", test_paste},
        {"stop", test_stop}, {"asks", test_asks}, {"late", test_late}, {"ssh", test_ssh}, {"held", test_held}, {"none", test_none}};
    ::signal(SIGPIPE, SIG_IGN);
    for (const auto& [name, run] : groups) {
        if (argc != 2 || name != argv[1]) continue;
        char dir[] = "terminals-XXXXXX";    // within the test's own working directory
        char real[4096];
        if (::mkdtemp(dir) == nullptr || ::realpath(dir, real) == nullptr) return 2;
        work = real;
        run();
        for (const char* f : {"/pid", "/stubborn", "/while", "/stop", "/asked", "/ssh"}) ::unlink((work + f).c_str());
        ::rmdir(work.c_str());
        if (failures != 0) return 1;
        std::printf("app_terminals_functional_test %s: ok\n", name.c_str());
        return 0;
    }
    std::fprintf(stderr, "usage: app_terminals_functional_test create|modes|resize|exit|close|env|relink|flood|paste|stop|asks|held|none\n");
    return 2;
}
