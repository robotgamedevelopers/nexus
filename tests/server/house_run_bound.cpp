// No housekeeping run outlives what started it (src/server/housekeeping_posix.h runMain, Server::houseEnd,
// models/Housekeeping.tla NoRunWithoutServer). Before 2026-12-03 a run lived in its own process group and nothing ended
// it with its server: on mini-m5, whose disk was under the low mark, every server a test started left one scanning the
// machine's temporary directories, 491 at once.
//
//   house_run_bound <nexus-server-seams> <dir>
//
// Functional: real processes, a real server and its control socket, in <dir> (made new, removed at the start). Each run
// is held open by the test build's seam (NEXUS_TEST_HOUSE_HOLD_MS), so it is going when what started it ends:
//   parent  a run started by a process that then exits ends itself at once (watchParent), never left behind
//   stop    a run the server started (asked by name) ends with the server's stop: reaped by the server before it exits
//           (Server::houseEnd), and the server says so in its log

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace {

int failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

using Clock = std::chrono::steady_clock;

// Long enough that a run the test does not see end is still going at every check; never waited out.
constexpr const char* kHold = "NEXUS_TEST_HOUSE_HOLD_MS=600000";

std::string readFile(const std::string& path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

bool alive(pid_t pid) { return ::kill(pid, 0) == 0 || errno != ESRCH; }

// `args` as a child with this process's environment, each of `env` (NAME=value) in place of any of the same name, its
// output and errors to `log`.
pid_t spawn(const std::vector<std::string>& args, const std::vector<std::string>& env, const std::string& log) {
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    std::vector<std::string> a = args, e;
    for (char** p = environ; *p != nullptr; ++p) {
        const std::string v = *p;
        const bool replaced = std::any_of(env.begin(), env.end(), [&](const std::string& x) {
            return v.compare(0, x.find('=') + 1, x, 0, x.find('=') + 1) == 0;
        });
        if (!replaced) e.push_back(v);
    }
    e.insert(e.end(), env.begin(), env.end());
    std::vector<char*> argv, envp;
    for (auto& s : a) argv.push_back(s.data());
    argv.push_back(nullptr);
    for (auto& s : e) envp.push_back(s.data());
    envp.push_back(nullptr);
    pid_t pid = -1;
    if (posix_spawn(&pid, a[0].c_str(), &files, nullptr, argv.data(), envp.data()) != 0) pid = -1;
    posix_spawn_file_actions_destroy(&files);
    return pid;
}

// Whether `pid` is gone within `ms`, looking every 10 ms.
bool goneWithin(pid_t pid, int ms) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (alive(pid)) {
        if (Clock::now() >= end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

// The run's arguments as a server gives them (housekeeping::runArgs, then --parent with the starter's pid), with
// nothing to scan: one empty root.
std::vector<std::string> runCommand(const std::string& server, const std::string& dir, pid_t parent) {
    return {server, "housekeep-run", "--home", dir + "/home", "--root", dir + "/root", "--reason", "asked", "--parent",
            std::to_string(parent), "--dir", dir + "/run"};
}

// A run started by a process that exits at once: the run ends itself (watchParent), well inside a second.
void parentGone(const std::string& server, const std::string& dir) {
    ::mkdir((dir + "/root").c_str(), 0700);
    ::mkdir((dir + "/run").c_str(), 0700);
    int fds[2];
    CHECK(::pipe(fds) == 0);
    const pid_t middle = ::fork();
    if (middle == 0) {
        ::close(fds[0]);
        const pid_t run = spawn(runCommand(server, dir, ::getpid()), {kHold, "HOME=" + dir + "/home"},
            dir + "/parent-run.log");
        (void)!::write(fds[1], &run, sizeof run);
        ::_exit(run > 0 ? 0 : 1);
    }
    ::close(fds[1]);
    pid_t run = -1;
    CHECK(::read(fds[0], &run, sizeof run) == static_cast<ssize_t>(sizeof run));
    ::close(fds[0]);
    int status = 0;
    CHECK(::waitpid(middle, &status, 0) == middle && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(run > 0);
    if (run <= 0) return;
    const bool gone = goneWithin(run, 3000);
    CHECK(gone);
    if (!gone) ::kill(run, SIGKILL);   // the planted bug's run: never left behind by the test either
    CHECK(readFile(dir + "/parent-run.log").find("the server that started this run is gone") != std::string::npos);
}

int connectTo(const std::string& dir) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = dir + "/server.sock";
    std::memcpy(addr.sun_path, path.c_str(), std::min(path.size() + 1, sizeof addr.sun_path));
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

// One request on the control socket and its first line.
std::string ask(const std::string& dir, const std::string& request) {
    const int fd = connectTo(dir);
    if (fd < 0) return {};
    const std::string line = request + "\n";
    (void)!::write(fd, line.data(), line.size());
    std::string reply;
    char c = 0;
    while (::read(fd, &c, 1) == 1 && c != '\n') reply += c;
    ::close(fd);
    return reply;
}

// A run the server started ends with the server's stop: gone when the server has exited, and said in its log.
void serverStop(const std::string& server, const std::string& dir) {
    const std::string sdir = dir + "/server";
    ::mkdir(sdir.c_str(), 0700);
    const std::string home = "HOME=" + dir + "/home";
    const pid_t serving = spawn({server, "serve", "--dir", sdir}, {kHold, home}, dir + "/serve.log");
    CHECK(serving > 0);
    if (serving <= 0) return;
    const auto end = Clock::now() + std::chrono::seconds(30);
    while (connectTo(sdir) < 0 && Clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const std::string reply = ask(sdir, "housekeep");
    CHECK(reply.rfind("OK ", 0) == 0);
    const pid_t run = reply.rfind("OK ", 0) == 0 ? static_cast<pid_t>(std::atoi(reply.c_str() + 3)) : -1;
    CHECK(run > 0 && alive(run));
    const pid_t stopping = spawn({server, "stop", "--dir", sdir}, {home}, dir + "/stop.log");
    int status = 0;
    CHECK(stopping > 0 && ::waitpid(stopping, &status, 0) == stopping && WIFEXITED(status) &&
        WEXITSTATUS(status) == 0);
    CHECK(::waitpid(serving, &status, 0) == serving && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    if (run <= 0) return;
    // At the server's exit, not after: the server reaped its run (a run left to notice its parent gone is still going).
    const bool goneAtExit = !alive(run);
    CHECK(goneAtExit);
    CHECK(readFile(dir + "/serve.log").find("ended with the server") != std::string::npos);
    if (!goneAtExit && !goneWithin(run, 3000)) ::kill(run, SIGKILL);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: house_run_bound <nexus-server-seams> <dir>\n");
        return 2;
    }
    const std::string server = argv[1], dir = argv[2];
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir + "/home", ec);
    parentGone(server, dir);
    serverStop(server, dir);
    if (failures != 0) {
        std::fprintf(stderr, "house_run_bound: %d failure(s); logs in %s\n", failures, dir.c_str());
        return 1;
    }
    std::filesystem::remove_all(dir, ec);
    std::printf("house_run_bound: ok\n");
    return 0;
}
