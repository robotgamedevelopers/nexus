// Functional test of the time at the start of every line of server.log (src/server/log_stamp.h) as the real program:
// `nexus-server serve`, started as `new`, the supervisor and a handover start it (its standard output and error the
// file server.log), with a drivers file whose one driver writes a line of its own to standard error whenever it runs
// (the health check starts it with --check at the server's start). Every line in server.log, the server's own and the
// driver's, starts with the stamp, `YYYY-MM-DDTHH:MM:SS.mmmZ `. Real processes, files and
// a socket, so functional.
//
// Usage: server_log <nexus-server> <dir>, with <dir> a directory of this test's own (a Unix socket's path must be
// short, so it is under /tmp, named for the build tree: tests/link/CMakeLists.txt).

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

extern char** environ;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

const std::string kDriverLine = "the driver's own line on standard error";

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string readFile(const std::string& path) {
    std::ifstream in(path);
    std::stringstream s;
    s << in.rdbuf();
    return s.str();
}

bool writeFile(const std::string& path, const std::string& text, mode_t mode) {
    {
        std::ofstream out(path);
        out << text;
        if (!out.flush()) return false;
    }
    return ::chmod(path.c_str(), mode) == 0;
}

// The stamp's shape, written out here rather than taken from the code under test.
bool stamped(const std::string& line) {
    static const std::string kShape = "dddd-dd-ddTdd:dd:dd.dddZ ";
    if (line.size() < kShape.size()) return false;
    for (std::size_t i = 0; i < kShape.size(); ++i) {
        const char c = line[i];
        if (kShape[i] == 'd' ? (c < '0' || c > '9') : c != kShape[i]) return false;
    }
    return true;
}

// Runs `argv` with standard input /dev/null and standard output and error appended to `log`, in a session of its own,
// as `new` starts `serve`. Its pid, or -1.
pid_t start(const std::vector<std::string>& argv, const std::string& log, int input = -1) {
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    if (input < 0) posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    else posix_spawn_file_actions_adddup2(&files, input, 0);
    posix_spawn_file_actions_addopen(&files, 1, log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    posix_spawn_file_actions_adddup2(&files, 1, 2);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
    std::vector<std::string> args = argv;
    std::vector<char*> raw;
    for (std::string& a : args) raw.push_back(a.data());
    raw.push_back(nullptr);
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, raw[0], &files, &attr, raw.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    return rc == 0 ? pid : -1;
}

// Runs `argv` to its end with its output to /dev/null; its exit status, or -1.
int run(const std::vector<std::string>& argv) {
    const pid_t pid = start(argv, "/dev/null");
    if (pid < 0) return -1;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool waitUntil(const std::function<bool()>& done, int seconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < until) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return done();
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: server_log <nexus-server> <dir>\n");
        return 2;
    }
    const std::string server = argv[1];
    const std::string top = argv[2];
    const std::string dir = top + "/server";
    const std::string home = top + "/home";
    const std::string work = top + "/work";
    const std::string log = dir + "/server.log";
    run({"/bin/rm", "-rf", top});
    CHECK(::mkdir(top.c_str(), 0700) == 0 && ::mkdir(dir.c_str(), 0700) == 0 && ::mkdir(home.c_str(), 0700) == 0 &&
          ::mkdir(work.c_str(), 0700) == 0);
    CHECK(::setenv("HOME", home.c_str(), 1) == 0);
    // paths() fails before server.log can be resolved or the relay started.
    const auto early = top + "/early.log";
    const pid_t refused = start({server, "serve", "--dir", dir + "/" + std::string(512, 'x')}, early);
    int earlyStatus = 0;
    CHECK(refused > 0 && ::waitpid(refused, &earlyStatus, 0) == refused &&
          WIFEXITED(earlyStatus) && WEXITSTATUS(earlyStatus) == 1);
    CHECK(stamped(readFile(early)) && has(readFile(early), "give a shorter directory"));
    // The driver writes its line to standard error each time it runs, then answers --check as a driver does.
    const std::string driver = top + "/driver";
    CHECK(writeFile(driver,
                    "#!/bin/sh\n"
                    "echo \"" + kDriverLine + "\" >&2\n"
                    "echo '{\"kind\":\"hello\",\"protocol\":1,\"harness\":\"fake\",\"features\":[\"check\",\"limit\"]}'\n"
                    "echo '{\"kind\":\"ready\"}'\n",
                    0700));
    CHECK(writeFile(dir + "/drivers", "driver fake " + driver + "\nai ada fake " + work + "\n", 0600));
    // An unknown key in the config: one more line of the server's own, written before it serves.
    CHECK(writeFile(dir + "/config", "port 9\n", 0600));

    // Begin at the size limit. Both the server and its relay must follow the new name,
    // even though each inherited an older relay's unmarked file. Keep that
    // writer alive across two fresh starts, independent of the swap path.
    CHECK(writeFile(log, "previous generation\n", 0600));
    CHECK(::truncate(log.c_str(), 16 * 1024 * 1024) == 0);
    // The no-path form of log-relay, as started by earlier builds, holds
    // the same descriptor until EOF and knows nothing about rotations.
    int legacy[2];
    if (::pipe(legacy) != 0) return 1;
    CHECK(::fcntl(legacy[1], F_SETFD, FD_CLOEXEC) == 0);
    const pid_t relay = start({server, "log-relay"}, log, legacy[0]);
    ::close(legacy[0]);
    if (relay < 0) { ::close(legacy[1]); return 1; }
    const auto tail = [](const std::string& path) {
        std::ifstream input(path);
        input.seekg(16 * 1024 * 1024);
        std::string text, part;
        while (std::getline(input, part)) {
            if (stamped(part)) text += part.substr(25) + "\n";
        }
        return text;
    };
    CHECK(::write(legacy[1], "before\n", 7) == 7);
    CHECK(waitUntil([&] { return tail(log) == "before\n"; }, 10));
    const pid_t pid = start({server, "serve", "--dir", dir}, log);
    CHECK(pid > 0);
    CHECK(waitUntil([&] { return run({server, "status", "--dir", dir}) == 0; }, 30));
    // The health check runs the driver at the start; its line reaches the log through the relay.
    CHECK(waitUntil([&] { return has(readFile(log), kDriverLine); }, 30));
    CHECK(run({server, "stop", "--dir", dir}) == 0);
    int status = 0;
    CHECK(waitUntil([&] { return ::waitpid(pid, &status, WNOHANG) == pid; }, 30));

    struct stat previous{}, current{};
    CHECK(::write(legacy[1], "between\n", 8) == 8);
    CHECK(waitUntil([&] { return tail(log + ".legacy") == "before\nbetween\n"; }, 10));
    CHECK(::stat((log + ".legacy").c_str(), &previous) == 0);
    CHECK(::stat(log.c_str(), &current) == 0 && (current.st_mode & 0777) == 0600 && current.st_ino != previous.st_ino);
    const std::string text = readFile(log);
    std::istringstream lines(text);
    std::string line;
    int count = 0;
    bool driverStamped = false;
    bool servingStamped = false;
    bool configStamped = false;
    while (std::getline(lines, line)) {
        ++count;
        if (!stamped(line)) {
            std::fprintf(stderr, "server_log: a line with no stamp: %s\n", line.c_str());
            ++failures;
            continue;
        }
        const std::string rest = line.substr(25);
        driverStamped = driverStamped || rest == kDriverLine;
        servingStamped = servingStamped || rest.rfind("nexus-server: serving on ", 0) == 0;
        configStamped = configStamped || has(rest, "\"port\" is not a setting");
    }
    CHECK(count > 0);
    CHECK(driverStamped);
    CHECK(servingStamped);
    CHECK(configStamped);
    CHECK(::truncate(log.c_str(), 16 * 1024 * 1024) == 0);
    const pid_t fresh = start({server, "serve", "--dir", dir}, log);
    CHECK(fresh > 0);
    CHECK(waitUntil([&] { return run({server, "status", "--dir", dir}) == 0; }, 30));
    CHECK(run({server, "stop", "--dir", dir}) == 0);
    CHECK(waitUntil([&] { return ::waitpid(fresh, &status, WNOHANG) == fresh; }, 30));
    CHECK(::write(legacy[1], "after\n", 6) == 6);
    ::close(legacy[1]);
    CHECK(waitUntil([&] { return ::waitpid(relay, &status, WNOHANG) == relay; }, 10));
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(::stat((log + ".1").c_str(), &previous) == 0 && previous.st_size == 16 * 1024 * 1024);
    CHECK(tail(log + ".legacy") == "before\nbetween\nafter\n");
    if (failures != 0) std::printf("--- server log ---\n%s------------------\n", text.c_str());
    run({"/bin/rm", "-rf", top});
    std::printf("server_log: %d lines, %s\n", count, failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
