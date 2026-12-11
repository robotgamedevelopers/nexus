// The bench test of an AI run as its own Unix user (docs/ai-users.md, "Tests"): nexus's launcher started by real sudo
// as a real AI user, with a fake harness. Needs a machine where that user exists, it and the person running the test
// are in the group nexus-ai, and the person's sudo may start programs as it without a password (mini-m5: stella). It
// writes only under a directory of its own in /private/tmp (the user's side made and removed as the user); the user
// itself, its home and its groups are never touched. A missing user, group or sudo fails the test; nothing skips.
//
//   ai_user_bench <nexus binary> <user>
//
// What it shows, through real sudo and a real other user:
//   - the runtime publishes (bin/nexus and a mirrored program directory) and the user can run it;
//   - the driver runs as the user, with the user's own HOME, and an environment of the allow-list alone (a variable
//     of the test's own and sudo's SUDO_* never reach it);
//   - the login is seeded into the user's harness home, a renewal the harness writes comes back into the server's
//     store, and when the last launch leaves, the file it acknowledged is taken away;
//   - a SIGKILL of sudo's process group (the server ending a driver) leaves nothing of the user's running.
//
// The launcher's bench options (--channel <socket>, --home <dir>) stand in for descriptor 4 and the user's home: the
// person's broad bench sudo refuses `-C 5` without the fleet's rule (closefrom_override), and the user's real home
// stays untouched. The fixed sudo rule cannot pass them.

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "server/ai_launch.h"
#include "server/ai_user.h"

extern char** environ;

namespace {

using namespace nexus::server::aiuser;

int failures = 0;
#define CHECK(c)                                                                                \
    do {                                                                                        \
        if (!(c)) {                                                                             \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
            ++failures;                                                                         \
        }                                                                                       \
    } while (0)

int run(const std::vector<std::string>& argv) {
    std::vector<char*> raw;
    std::vector<std::string> copy = argv;
    for (std::string& a : copy) raw.push_back(a.data());
    raw.push_back(nullptr);
    pid_t pid = -1;
    if (::posix_spawn(&pid, raw[0], nullptr, nullptr, raw.data(), environ) != 0) return -1;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool writeText(const std::string& path, const std::string& text, mode_t mode) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    out.close();
    return out && ::chmod(path.c_str(), mode) == 0;
}

std::string readText(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

// One launch: sudo, the launcher, the fake harness, our ends of its standard input and output.
struct Launch {
    pid_t sudo = -1;
    int in = -1, out = -1;
    std::string buffered;

    // The next line of the driver's output, or "" after timeoutMs.
    std::string line(int timeoutMs) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        for (;;) {
            if (const auto nl = buffered.find('\n'); nl != std::string::npos) {
                std::string l = buffered.substr(0, nl);
                buffered.erase(0, nl + 1);
                return l;
            }
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                until - std::chrono::steady_clock::now()).count();
            if (left <= 0) return {};
            struct pollfd p {out, POLLIN, 0};
            if (::poll(&p, 1, static_cast<int>(left)) <= 0) continue;
            char buf[4096];
            const ssize_t n = ::read(out, buf, sizeof buf);
            if (n <= 0) return {};
            buffered.append(buf, static_cast<std::size_t>(n));
        }
    }
    // Wait for sudo to end (timeoutMs), its exit status or -1.
    int wait(int timeoutMs) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (std::chrono::steady_clock::now() < until) {
            int status = 0;
            if (::waitpid(sudo, &status, WNOHANG) == sudo) {
                sudo = -1;
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return -1;
    }
};

Launch start(const std::string& dir, const std::string& root, const std::string& user, const Spec& spec,
             const std::string& storeHarness, std::string* why) {
    Launch l;
    const std::string sock = dir + "/chan.sock";
    ::unlink(sock.c_str());
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, sock.c_str(), sock.size());
    if (listener < 0 || ::bind(listener, reinterpret_cast<const struct sockaddr*>(&addr), sizeof addr) != 0 ||
            ::chmod(sock.c_str(), 0666) != 0 || ::listen(listener, 1) != 0) {
        *why = "cannot listen on " + sock + ": " + std::strerror(errno);
        return l;
    }
    int inPipe[2], outPipe[2];
    if (::pipe(inPipe) != 0 || ::pipe(outPipe) != 0) {
        *why = std::string("pipe: ") + std::strerror(errno);
        return l;
    }
    std::vector<std::string> argv = {kSudo, "-n", "-u", user, "--", runtimeProgram(root), "server", kLaunchVerb, user,
                                     "--channel", sock, "--home", dir + "/run/home"};
    // A variable of the test's own: the driver must never see it.
    ::setenv("NEXUS_AI_USER_BENCH_LEAK", "leaked", 1);
    l.sudo = ::fork();
    if (l.sudo == 0) {
        ::setpgid(0, 0);   // its own group, as the server starts a driver: killpg below is the server's end
        ::dup2(inPipe[0], 0);
        ::dup2(outPipe[1], 1);
        for (int fd : {inPipe[0], inPipe[1], outPipe[0], outPipe[1], listener}) ::close(fd);
        std::vector<char*> raw;
        for (std::string& a : argv) raw.push_back(a.data());
        raw.push_back(nullptr);
        ::execv(raw[0], raw.data());
        _exit(127);
    }
    ::setpgid(l.sudo, l.sudo);
    ::close(inPipe[0]);
    ::close(outPipe[1]);
    l.in = inPipe[1];
    l.out = outPipe[0];
    struct pollfd p {listener, POLLIN, 0};
    if (::poll(&p, 1, 30000) <= 0) {
        *why = "the launcher never connected to " + sock;
        ::close(listener);
        return l;
    }
    const int fd = ::accept(listener, nullptr, nullptr);
    ::close(listener);
    if (fd < 0) {
        *why = std::string("accept: ") + std::strerror(errno);
        return l;
    }
    std::thread(serveChannel, fd, spec, storeHarness).detach();
    return l;
}

const char* kFakeHarness = R"SH(#!/bin/sh
# The fake harness: says who it runs as and what it was given, renews its login, then waits.
h="$HOME/.nexus/server/harness/codex/acct"
echo "user $(/usr/bin/id -un)"
echo "home $HOME"
echo "login $(/bin/cat "$h/.codex/auth.json" 2>/dev/null)"
echo "receipt $(/bin/cat "$h/.nexus-enrolled" 2>/dev/null)"
echo "env $(/usr/bin/env | /usr/bin/cut -d= -f1 | /usr/bin/sort | /usr/bin/tr '\n' ' ')"
echo "mode $(stat -c %a "$h/.codex/auth.json" 2>/dev/null || stat -f %Lp "$h/.codex/auth.json")"
if [ "$1" = renew ]; then
    printf token-2 > "$h/.codex/auth.json.new" && /bin/mv "$h/.codex/auth.json.new" "$h/.codex/auth.json"
    echo ready
    read line
    echo "bye $line"
    exit 0
fi
/bin/sleep 300 &
echo "child $!"
echo ready
wait
)SH";

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: ai_user_bench <nexus binary> <user>\n");
        return 2;
    }
    char real[PATH_MAX];
    if (::realpath(argv[1], real) == nullptr) {
        std::fprintf(stderr, "ai_user_bench: no %s\n", argv[1]);
        return 1;
    }
    const std::string nexus = real, user = argv[2];
    ::signal(SIGPIPE, SIG_IGN);

    char tmpl[] = "/private/tmp/nexus-ai-user-bench-XXXXXX";
    // 0755, as /Users/Shared above the real runtime root is readable: the launcher, as the user, then resolves its own
    // path through bin/nexus into the published bundle, as it does in place (under 0711 realpath fails for the user,
    // and the unresolved path hid a launcher that took the bundle's Contents for its root).
    if (::mkdtemp(tmpl) == nullptr || ::chmod(tmpl, 0755) != 0) {
        std::fprintf(stderr, "ai_user_bench: cannot make a directory in /private/tmp\n");
        return 1;
    }
    const std::string dir = tmpl, root = dir + "/root", fake = dir + "/fake";
    const std::string storeHarness = dir + "/store/harness/codex/acct";
    std::string why;
    // The user's side of the test, made as the user (the user's own home stays untouched), in a directory the group
    // nexus-ai may write.
    CHECK(::mkdir((dir + "/run").c_str(), 0700) == 0);
    CHECK(run({"/usr/bin/chgrp", kGroup, dir + "/run"}) == 0 && ::chmod((dir + "/run").c_str(), 0730) == 0);
    CHECK(run({kSudo, "-n", "-u", user, "--", "/bin/mkdir", "-m", "0700", dir + "/run/home"}) == 0);
    CHECK(::mkdir(fake.c_str(), 0755) == 0 && ::mkdir((fake + "/bin").c_str(), 0755) == 0);
    CHECK(writeText(fake + "/bin/harness", kFakeHarness, 0755));
    CHECK(run({"/bin/mkdir", "-p", storeHarness + "/.codex"}) == 0);
    CHECK(::chmod((dir + "/store").c_str(), 0700) == 0);
    CHECK(writeText(storeHarness + "/.codex/auth.json", "token-1", 0600));
    CHECK(writeText(storeHarness + "/.nexus-enrolled", "enrolled", 0600));

    // The runtime, as the server publishes it.
    std::vector<std::string> did;
    const bool published = publish(root, nexus, {fake}, false, &why, &did);
    if (!published) std::fprintf(stderr, "ai_user_bench: publish: %s\n", why.c_str());
    CHECK(published);
    CHECK(did.size() == 2);
    struct stat st {};
    CHECK(::stat(root.c_str(), &st) == 0 && (st.st_mode & 07777) == 0750);
    const std::string harness = mirrorOf(root, fake) + "/bin/harness";

    Spec spec;
    spec.user = user;
    spec.argv = {harness, "renew"};
    spec.env = {"LANG=C", "NEXUS_WALL_READ=/nowhere"};
    spec.cwd = "/";
    spec.provider = "codex";
    spec.account = "acct";
    spec.logins = readLogins("codex", storeHarness);
    CHECK(spec.logins.size() == 2);

    // 1. A launch: as the user, the login seeded, the renewal back, the file taken away at the end.
    if (published) {
        Launch l = start(dir, root, user, spec, storeHarness, &why);
        if (l.sudo < 0 || !why.empty()) std::fprintf(stderr, "ai_user_bench: %s\n", why.c_str());
        CHECK(why.empty());
        std::vector<std::string> said;
        for (std::string s; (s = l.line(30000)) != "ready";) {
            if (s.empty()) break;
            said.push_back(s);
        }
        std::set<std::string> names;
        bool sawUser = false, sawHome = false, sawLogin = false, sawReceipt = false, sawMode = false;
        for (const std::string& s : said) {
            std::fprintf(stderr, "  harness: %s\n", s.rfind("env ", 0) == 0 ? "env (names checked)" : s.c_str());
            if (s == "user " + user) sawUser = true;
            if (s == "home " + dir + "/run/home") sawHome = true;
            if (s == "login token-1") sawLogin = true;
            if (s == "receipt enrolled") sawReceipt = true;
            if (s == "mode 600") sawMode = true;
            if (s.rfind("env ", 0) == 0) {
                std::istringstream in(s.substr(4));
                for (std::string n; in >> n;) names.insert(n);
            }
        }
        CHECK(sawUser);
        CHECK(sawHome);
        CHECK(sawLogin);
        CHECK(sawReceipt);
        CHECK(sawMode);
        const std::set<std::string> allowed = {"HOME", "USER", "LOGNAME", "SHELL", "PATH", "TMPDIR", "TMPPREFIX",
            "LANG", "NEXUS_WALL_READ", "NEXUS_WALL_WRITE", "PWD", "SHLVL", "_", "OLDPWD"};
        CHECK(!names.empty());
        for (const std::string& n : names) {
            if (allowed.count(n) == 0) std::fprintf(stderr, "  the driver saw %s\n", n.c_str());
            CHECK(allowed.count(n) == 1);
        }
        // The renewal, back in the server's store (the launcher looks every half second).
        bool renewed = false;
        for (int i = 0; i < 100 && !renewed; ++i) {
            renewed = readText(storeHarness + "/.codex/auth.json") == "token-2";
            if (!renewed) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        CHECK(renewed);
        CHECK(::stat((storeHarness + "/.codex/auth.json").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
        CHECK(l.in >= 0 && ::write(l.in, "end\n", 4) == 4);
        CHECK(l.line(10000) == "bye end");
        CHECK(l.wait(20000) == 0);
        ::close(l.in);
        ::close(l.out);
        // The last launch took the acknowledged login away; the receipt stays.
        const std::string userHarness = dir + "/run/home/.nexus/server/harness/codex/acct";
        CHECK(run({kSudo, "-n", "-u", user, "--", "/bin/test", "-e", userHarness + "/.codex/auth.json"}) == 1);
        CHECK(run({kSudo, "-n", "-u", user, "--", "/bin/test", "-e", userHarness + "/.nexus-enrolled"}) == 0);
    }

    // 2. The server's SIGKILL of the driver's group: nothing of the user's left running.
    if (published) {
        spec.argv = {harness, "hang"};
        spec.logins = readLogins("codex", storeHarness);
        why.clear();
        Launch l = start(dir, root, user, spec, storeHarness, &why);
        CHECK(why.empty());
        pid_t child = -1;
        for (std::string s; (s = l.line(30000)) != "ready";) {
            if (s.empty()) break;
            if (s.rfind("child ", 0) == 0) child = static_cast<pid_t>(std::atoi(s.c_str() + 6));
            if (s == "login token-2") std::fprintf(stderr, "  harness: seeded with the renewal\n");
        }
        CHECK(child > 0);
        CHECK(l.sudo > 0 && ::killpg(l.sudo, SIGKILL) == 0);
        CHECK(l.wait(10000) >= 0);
        bool gone = false;
        for (int i = 0; i < 100 && !gone && child > 0; ++i) {
            gone = ::kill(child, 0) != 0 && errno == ESRCH;   // EPERM: alive, as the other user
            if (!gone) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        CHECK(gone);
        ::close(l.in);
        ::close(l.out);
    }

    // Clean up: the user's side as the user, ours as us.
    CHECK(run({kSudo, "-n", "-u", user, "--", "/bin/rm", "-rf", dir + "/run/home"}) == 0);
    CHECK(run({"/bin/rm", "-rf", dir}) == 0);
    if (failures != 0) {
        std::fprintf(stderr, "ai_user_bench: %d failed\n", failures);
        return 1;
    }
    std::printf("ai_user_bench: ok\n");
    return 0;
}
