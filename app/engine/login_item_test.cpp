// nexus opened by hand where launchd is to have it (login_item.h): a launchd that refuses, is slow, or was only slow; and the login
// item behind a nexus that was opened by hand, which crashes or is quit. launchctl is a script here, in a directory of its own.

#include "app/engine/login_item.h"

#include "core/platform/platform.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::fprintf(stderr, "LOGIN ITEM FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                  \
        }                                                                                  \
    } while (0)

namespace {

using namespace nexus::app::engine;
namespace fs = std::filesystem;

volatile std::sig_atomic_t asked = 0;

// A launchctl that does `then`, where $n is how often it was asked.
struct Launchctl {
    fs::path at, asked;
    Launchctl(const fs::path& dir, const std::string& then) : at(dir / "launchctl"), asked(dir / "asked") {
        fs::remove(asked);
        std::ofstream(at) << "#!/bin/sh\necho \"$*\" >> '" << asked.string() << "'\nn=$(grep -c . '" << asked.string() << "')\n"
                          << then << "\n";
        CHECK(::chmod(at.c_str(), 0700) == 0);
    }
    HandOver over(int ask_ms) const {
        return hand_over([&] { return ask_launchd(at.string(), ask_ms); });
    }
    int times() const {
        std::ifstream in(asked);
        int n = 0;
        for (std::string line; std::getline(in, line); ++n)
            CHECK(line == "kickstart gui/" + std::to_string(::getuid()) + "/" + kLoginItem);
        return n;
    }
};

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

void by_hand(const fs::path& dir) {
    {
        const Launchctl it(dir, "exit 0");
        const auto over = it.over(20000);
        CHECK(over.leaves && over.say.empty() && it.times() == 1);
    }
    {   // refused: it stays, says so with the way to mend it, and asks no second time
        const Launchctl it(dir, "exit 113");
        const auto over = it.over(20000);
        CHECK(!over.leaves && it.times() == 1);
        CHECK(has(over.say, "will not be opened again") && has(over.say, "Login Items"));
    }
    {   // slow: no answer both times, and it does not say that macOS refused
        const Launchctl it(dir, "exec sleep 30");
        const auto over = it.over(300);
        CHECK(!over.leaves && has(over.say, "did not answer") && has(over.say, "Login Items"));
    }
    {   // slow, then started: the second look finds it, and this one gives way
        const Launchctl it(dir, "[ $n = 1 ] && exec sleep 60\nexit 0");
        const auto over = it.over(5000);
        CHECK(over.leaves && over.say.empty() && it.times() == 2);
    }
    CHECK(ask_launchd((dir / "none").string(), 20000) == Asked::refused);
    std::printf("ok   by hand: started, refused, slow, and slow then started\n");
}

// A process that listens, and ends in order or not, a moment later; and the two ways its last words fail: a number that could not be
// taken out as it was quit, and one that could not be written (a full disk) before it crashed.
enum class End { quit, crash, quit_not_cleared, crash_not_written, crash_again };
void behind(const fs::path& dir) {
    namespace cp = nexus::core::platform;
    const std::string socket = (dir / "client.sock").string(), lock = socket + ".lock";
    for (const End how : {End::crash, End::quit, End::quit_not_cleared, End::crash_not_written, End::crash_again, End::quit}) {
        int up[2];
        CHECK(::pipe(up) == 0);
        const pid_t holder = ::fork();
        CHECK(holder >= 0);
        if (holder == 0) {
            cp::Listener here;
            if (!cp::Listener::listen(socket, here).ok()) ::_exit(9);
            if (how == End::crash_not_written && ::truncate(lock.c_str(), 0) != 0) ::_exit(9);
            if (::write(up[1], "u", 1) != 1) ::_exit(9);
            ::usleep(300000);
            if (how == End::quit) here.close();
            else if (how == End::quit_not_cleared) (void)::unlink(socket.c_str());    // its number stays
            else (void)::raise(SIGKILL);
            ::_exit(0);
        }
        char c = 0;
        CHECK(::read(up[0], &c, 1) == 1);
        ::close(up[0]);
        ::close(up[1]);
        const auto end = holder_ended(socket, asked);
        bool held = true;
        std::int64_t pid = 0;
        CHECK(cp::read_lock_holder_pid(lock, held, pid).ok() && !held);     // it held still until then
        CHECK(end == (how == End::quit ? Ended::in_order : how == End::crash || how == End::crash_again ? Ended::crashed : Ended::unknown));
        int status = 0;
        CHECK(::waitpid(holder, &status, 0) == holder);
    }
    CHECK(holder_ended((dir / "none").string(), asked) == Ended::unknown);
    std::printf("ok   behind another nexus: it holds still, knows a crash from a quit, and does not take a doubt for a crash\n");
}

// SIGTERM to the one that holds still: it ends with 0, whenever it comes: before the wait, as it begins, and during it. launchd would
// open one that a signal ended again, and that one would open nexus once the other was quit.
void asked_while_it_waits(const fs::path& dir) {
    namespace cp = nexus::core::platform;
    const std::string socket = (dir / "asked.sock").string();
    cp::Listener here;      // never let go: a waiter that missed the signal would be there for good
    CHECK(cp::Listener::listen(socket, here).ok());
    for (int n = 0; n < 300; ++n) {
        int up[2];
        CHECK(::pipe(up) == 0);
        const pid_t waiter = ::fork();
        CHECK(waiter >= 0);
        if (waiter == 0) {
            (void)std::signal(SIGTERM, [](int) { asked = 1; });
            (void)::alarm(20);      // missed: this ends it, by a signal
            if (n == 0) (void)::raise(SIGTERM);
            if (::write(up[1], "u", 1) != 1) ::_exit(9);
            const auto end = holder_ended(socket, asked);
            ::_exit(asked != 0 && end == Ended::unknown ? 0 : 8);     // as the app: it was asked to end
        }
        char c = 0;
        CHECK(::read(up[0], &c, 1) == 1);
        ::close(up[0]);
        ::close(up[1]);
        if (n > 0) {
            if (n > 1) (void)::usleep(n == 2 ? 200000 : static_cast<useconds_t>(n % 60));   // 2: well into the wait
            CHECK(::kill(waiter, SIGTERM) == 0);
        }
        int status = 0;
        CHECK(::waitpid(waiter, &status, 0) == waiter);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    // The caller's own handler is there again afterwards.
    asked = 0;
    CHECK(std::signal(SIGTERM, [](int) { asked = 1; }) != SIG_ERR);
    here.close();
    CHECK(holder_ended(socket, asked) == Ended::in_order);
    CHECK(::raise(SIGTERM) == 0 && asked == 1);
    asked = 0;
    std::printf("ok   behind another nexus and asked to end, before the wait or in it: it ends with 0\n");
}

#if defined(__APPLE__)
void which(const fs::path& dir) {
    const auto program = (dir / "Nexus").string(), plist = (dir / "item.plist").string();
    std::ofstream(program) << "x";
    std::ofstream(dir / "other") << "x";
    const auto runs = [&](const std::string& words, const std::string& again) {
        std::ofstream(plist) << "<?xml version=\"1.0\" encoding=\"UTF-8\"?><plist version=\"1.0\"><dict><key>ProgramArguments</key>" << words
                             << again << "</dict></plist>";
        return login_item_runs(plist, program);
    };
    const std::string mine = "<array><string>" + program + "</string></array>";
    const std::string fault = "<key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>";
    CHECK(runs(mine, fault));
    CHECK(!runs(mine, "") && !runs(mine, "<key>KeepAlive</key><true/>"));
    CHECK(!runs(mine, "<key>KeepAlive</key><dict><key>SuccessfulExit</key><true/></dict>"));
    CHECK(!runs("<array><string>" + (dir / "other").string() + "</string></array>", fault));
    CHECK(!runs("<array><string>/bin/sh</string><string>-c</string><string>exec x</string></array>", fault));     // v1's
    CHECK(!runs("<string>x</string>", fault) && !runs("<array><string></string></array>", fault));
    std::ofstream(plist) << "no plist";
    CHECK(!login_item_runs(plist, program) && !login_item_runs((dir / "none").string(), program));
    std::printf("ok   which login item is this program's\n");
}
#endif

}  // namespace

int main(int argc, char** argv) {
    CHECK(argc == 2);
    std::string at = std::string(argv[1]) + "/login-item.XXXXXX";
    CHECK(::mkdtemp(at.data()) != nullptr);
    const fs::path dir = fs::canonical(at);
    by_hand(dir);
    behind(dir);
    asked_while_it_waits(dir);
#if defined(__APPLE__)
    which(dir);
#endif
    fs::remove_all(dir);
    std::printf("login_item_test: passed\n");
    return 0;
}
