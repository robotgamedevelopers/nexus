// The parent, command launcher and fixture are separate processes. Every path belongs
// to the fixture, including the lock that detects two running copies of a service.
#include "server/service_process.h"
#include "server/bounded_log.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using nexus::server::ManagedService;
using nexus::server::ServiceProcesses;

namespace {
constexpr char argument[] = "two words; $HOME * 'quoted' $(false)";

void require(bool condition, const char* why) {
    if (!condition) throw std::runtime_error(why);
}

class Temp {
public:
    Temp() {
        const char* root = std::getenv("TMPDIR"); // a runner's own job temp; /tmp is unwritable in its sandbox
        std::string pattern = std::string(root != nullptr && root[0] == '/' ? root : "/tmp") + "/nexus-service-test-XXXXXX";
        require(::mkdtemp(pattern.data()), "could not make temporary directory");
        path = fs::canonical(pattern);
    }
    std::function<std::string()> leasePath() const {
        return [this] { return (path / "service-leases").string(); };
    }
    ~Temp() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

std::string contents(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
}

int starts(const fs::path& path) {
    const auto records = contents(path / "starts");
    return static_cast<int>(std::count(records.begin(), records.end(), '\n'));
}

bool fixtureStopped(const fs::path& path) {
    const int fd = ::open((path / "active").c_str(), O_RDWR);
    if (fd < 0) return false;
    const bool stopped = ::flock(fd, LOCK_EX | LOCK_NB) == 0;
    ::close(fd);
    return stopped;
}

template<class Predicate>
bool eventually(Predicate satisfied, std::chrono::milliseconds budget = 4000ms) {
    const auto until = std::chrono::steady_clock::now() + budget;
    do {
        if (satisfied()) return true;
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < until);
    return false;
}

// A second flock, acquired by the fixture itself, is independent of the server's
// ownership lock. An overlapping start leaves a permanent witness, even if it exits.
int fixture(const fs::path& dir, const std::string& mode, const char* arg) {
    const int guard = ::open((dir / "active").c_str(), O_CREAT | O_RDWR, 0600);
    if (guard < 0) return 70;
    if (::flock(guard, LOCK_EX | LOCK_NB) < 0) {
        std::ofstream(dir / "overlap") << "started while earlier group still held the lock\n";
        return 71;
    }
    const char* value = std::getenv("NEXUS_FIXTURE_VALUE");
    if (getpgrp() != getpid() || !value || std::string_view(value) != argument ||
        std::getenv("NEXUS_TEST_PARENT_ONLY") || std::string_view(arg) != argument || fs::current_path() != dir) {
        std::ofstream(dir / "bad-launch") << "wrong process group, environment, arguments, or working directory\n";
        return 72;
    }
    std::cout << "fixture stdout\n" << std::flush;
    std::cerr << "fixture stderr\n";
    if (mode == "detached") {
        const pid_t child = ::fork();
        if (child < 0) return 73;
        if (child == 0) {
            if (::setsid() < 0) ::_exit(74);
            std::ofstream(dir / "detached-ready") << "ready";
            if (!eventually([&] { return fs::exists(dir / "write"); })) ::_exit(75);
            if (::write(STDERR_FILENO, "after guard\n", 12) != 12) ::_exit(76);
            std::ofstream(dir / "survived") << "done";
            ::_exit(0);
        }
        if (!eventually([&] { return fs::exists(dir / "detached-ready"); })) return 74;
    }
    if (mode == "descendant") {
        // The leader exits on TERM. Its child ignores TERM and keeps the witness
        // lock, so reaping the leader alone cannot make the replacement safe.
        const pid_t child = ::fork();
        if (child < 0) return 73;
        if (child == 0) {
            ::signal(SIGTERM, SIG_IGN);
            std::ofstream(dir / "descendant-ready") << ::getpid() << '\n';
            // A bounded lifetime even if the implementation under test breaks.
            ::sleep(15);
            ::_exit(0);
        }
        if (!eventually([&] { return fs::exists(dir / "descendant-ready"); })) return 74;
    }
    std::ofstream(dir / "starts", std::ios::app) << mode << '\n';
    if (mode == "quick") return 19;
    eventually([&] { return fs::exists(dir / "release"); }, 15000ms);
    return 0;
}

// A process group of the test's own (its leader sleeps), standing for a group the lease marker names: the service's own
// from an earlier run, or a stranger's that took the same number after that one had ended.
class Group {
public:
    Group() {
        pid_ = ::fork();
        require(pid_ >= 0, "could not fork a process group");
        if (pid_ == 0) {
            ::setpgid(0, 0);
            ::sleep(15);  // a bounded lifetime even if the test breaks
            ::_exit(0);
        }
        ::setpgid(pid_, pid_);
    }
    ~Group() { stop(); }
    Group(const Group&) = delete;
    Group& operator=(const Group&) = delete;
    pid_t pid() const { return pid_; }
    void stop() {
        if (pid_ <= 0) return;
        ::kill(pid_, SIGKILL);
        while (::waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
        pid_ = -1;
    }
private:
    pid_t pid_ = -1;
};

// Writes the service's lease marker as a helper killed before it could clear it would leave it.
void markLease(const fs::path& dir, const std::string& marker) {
    const auto lock = dir / "service-leases" / "fixture.lock";
    fs::create_directories(lock.parent_path());
    fs::permissions(lock.parent_path(), fs::perms::owner_all);
    const int fd = ::open(lock.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    require(fd >= 0, "could not write the lease marker");
    const bool wrote = ::write(fd, marker.data(), marker.size()) == static_cast<ssize_t>(marker.size());
    ::close(fd);
    require(wrote, "could not write the lease marker");
}

ManagedService spec(const std::string& self, const fs::path& dir, const std::string& mode) {
    ManagedService service;
    service.name = "fixture";
    service.argv = {self, "fixture", dir.string(), mode, argument};
    service.env = {{"HOME", dir.string()}, {"PATH", "/usr/bin:/bin"}, {"NEXUS_FIXTURE_VALUE", argument}};
    service.cwd = dir.string();
    service.log = (dir / "service.log").string();
    return service;
}

void pump(ServiceProcesses& processes, std::uint64_t now) {
    processes.tick(now);
    std::this_thread::sleep_for(10ms);
}

void rotation() {
    using namespace nexus::server::logstamp;
    Temp temp;
    const auto path = (temp.path / "service.log").string();
    const auto previous = path + ".1";
    std::ofstream(path) << "old";
    // A supervisor following the log must not rotate behind an older server's open descriptor.
    const int inherited = ::open(path.c_str(), O_WRONLY | O_APPEND);
    require(inherited >= 0 && appendLog(path, "following", kFollowOnly), "follow failed");
    require(::write(inherited, "relay", 5) == 5, "old relay write");
    ::close(inherited);
    require(contents(path) == "oldfollowingrelay" && !fs::exists(previous), "old relay left behind");
    fs::create_directory(previous);
    require(appendLog(path, "first", 4) && appendLog(path, "second", 4), "refusal stopped logging");
    const auto kept = contents(path);
    require(kept == "oldfollowingrelay\nnexus-server: cannot rotate log, continuing past size limit\nfirstsecond",
            "rotation warning missing, repeated or lost output");
    fs::remove(previous);
    require(appendLog(path, "next", 4) && contents(path) == "next" && contents(previous) == kept,
            "rotation did not recover");
    fs::remove(path);
    fs::create_symlink(previous, path);
    static int warnings = 0;
    const auto record = [] { ++warnings; };
    require(!appendLog(path, "unexpected", 4, 0, record) && contents(previous) == kept, "followed active log link");
    require(appendLog(path, "", 4, 0, record) && !appendLog(path, "again", 4, 0, record) && warnings == 1,
            "failure outside the log was silent or repeated");
    fs::remove(path);
    require(appendLog(path, "back", 4, 0, record), "log failed to recover");
    fs::remove(path);
    fs::create_directory(path);
    require(!appendLog(path, "next", 4, 0, record) && warnings == 2, "second outage went unreported");
}

void inheritedOutput() {
    using namespace nexus::server::logstamp;
    Temp temp;
    const auto path = (temp.path / "server.log").string();
    const auto held = path + ".held";
    const int fd = openServerLog(path);
    require(fd >= 0 && markedLog(fd), "fresh log missing marker");
    static int warnings = 0;
    const auto record = [] { ++warnings; };
    LogWriter writer{fd, true};
    static int calls = 0;
    writer.write = [](int out, const void* data, std::size_t) -> ssize_t {
        if (++calls == 1) return ::write(out, data, 2);
        errno = EIO;
        return -1;
    };
    require(appendLog(path, "one", 100, 0, record, writer) && calls == 2 && contents(path) == "one",
            "partial append duplicated its prefix or lost its suffix");
    require(warnings == 1, "partial write fallback went unreported");
    writer.write = ::write;
    require(appendLog(path, "-", 100, 0, record, writer), "named append did not recover");
    warnings = 0;
    fs::create_hard_link(path, held);
    require(openServerLog(path) < 0 && errno == EMLINK, "reopened a hard link");
    require(appendLog(path, "two", 100, 0, record, writer) && contents(held) == "one-two" && warnings == 1,
            "lost inherited output on a hard link");
    fs::remove(path);
    fs::create_directory(path);
    require(appendLog(path, "three", 100, 0, record, writer) && contents(held) == "one-twothree" && warnings == 1,
            "lost inherited output when a directory occupied the log path");
    fs::remove(held);
    require(!appendLog(path, "four", 100, 0, record, writer) && warnings == 1, "silent write to unlinked log");
    ::close(fd);
    int pipeEnds[2];
    require(::pipe(pipeEnds) == 0, "make synthetic relay");
    require(!appendInherited(pipeEnds[1], "loop"), "fallback fed a relay");
    ::close(pipeEnds[0]);
    ::close(pipeEnds[1]);
    const auto other = path + ".other";
    fs::create_directory(other);
    require(!appendLog(other, "no", 100, 0, record) && warnings == 2, "first outage hid a second target");
    fs::remove(other);
    require(appendLog(other, "back", 100, 0, record), "second target failed to recover");
    require(!appendLog(path, "no", 100, 0, record) && warnings == 2, "unrelated recovery repeated first notice");
}

void legacyAge() {
    using namespace nexus::server::logstamp;
    Temp temp;
    const auto path = (temp.path / "server.log").string();
    const auto old = path + ".legacy";
    std::ofstream(old) << "still writing";
    std::ofstream(path) << "full";
    struct stat st{};
    require(::stat(old.c_str(), &st) == 0, "read legacy timestamp");
    static std::time_t now;
    now = st.st_mtime + kLegacyAge;
    LogWriter writer{-1, true};
    writer.now = [] { return now; };
    const auto append = [&](std::string_view line) { return appendLog(path, line, 4, 0, systemLogFailure, writer); };
    require(append("A") && append("B") && contents(old) == "still writing", "replaced recent legacy writer");
    const auto kept = contents(path);
    const auto warning = kept.find("server.log.legacy has recent activity");
    require(warning != std::string::npos && kept.rfind("server.log.legacy") == warning && kept.ends_with("AB"),
            "recent legacy warning missing or repeated");
    ++now;
    require(append("C") && contents(old) == kept && contents(path) == "C", "stale legacy slot not reclaimed");
    fs::remove(path);
    require(appendLog(path, "full", kFollowOnly, 0, systemLogFailure, writer), "supervisor append");
    require(append("D") && contents(path + ".1") == "full" && contents(old) == kept,
            "supervisor-created log not marked");
}

void detachedOutput(const std::string& self) {
    Temp temp;
    ServiceProcesses services(self, temp.leasePath());
    // Block the logger's first append until shutdown is underway. The group
    // can disappear before either stream has reached the file.
    const int held = ::open((temp.path / "service.log").c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
    require(held >= 0 && ::flock(held, LOCK_EX) == 0, "hold service log");
    services.configure({spec(self, temp.path, "detached")}, 10000);
    require(eventually([&] { services.tick(10000); return starts(temp.path) == 1; }), "detached child not ready");
    std::thread release([held] {
        std::this_thread::sleep_for(250ms);
        ::close(held);
    });
    services.stop();
    const auto atStop = contents(temp.path / "service.log");
    release.join();
    require(atStop.find("fixture stderr") != std::string::npos, "guard returned before draining queued output");
    std::ofstream(temp.path / "write") << "go";
    require(eventually([&] {
        return fs::exists(temp.path / "survived") && contents(temp.path / "service.log").find("after guard") != std::string::npos;
    }), "output pipe closed when the service guard exited");
}

void keepAlive(const std::string& self) {
    Temp temp;
    ServiceProcesses services(self, temp.leasePath());
    std::uint64_t now = 10000;
    const auto path = temp.path / "service.log";
    std::ofstream(path) << "old";
    fs::resize_file(path, 16 * 1024 * 1024);
    services.configure({spec(self, temp.path, "quick")}, now);
    require(eventually([&] { services.tick(now); return starts(temp.path) == 1; }), "keepalive first start");
    for (int i = 0; i < 15; ++i) pump(services, now);
    require(starts(temp.path) == 1, "restarted repeatedly without advancing clock");
    require(eventually([&] { now += 1000; services.tick(now); return starts(temp.path) >= 2; }),
            "failed keepalive did not retry");
    services.configure({spec(self, temp.path, "holding")}, now);
    require(eventually([&] {
        now += 100; services.tick(now); return contents(temp.path / "starts").find("holding") != std::string::npos;
    }), "changed argv did not replace old service");
    require(fs::file_size(temp.path / "service.log.1") == 16 * 1024 * 1024, "previous log size changed");
    const auto log = contents(temp.path / "service.log");
    require(log.find("fixture stdout") != std::string::npos && log.find("fixture stderr") != std::string::npos,
            "missing child stdout or stderr");
    services.configure({}, now);
    require(eventually([&] { services.tick(now += 10000); return fixtureStopped(temp.path); }),
            "removing the assignment left its child running");
    const int count = starts(temp.path);
    for (int i = 0; i < 4; ++i) pump(services, now += 100000);
    require(starts(temp.path) == count && !fs::exists(temp.path / "overlap"), "removed service restarted or overlapped");
    services.stop();
}

void scheduled(const std::string& self, const char* tracePath = nullptr) {
    Temp temp;
    auto service = spec(self, temp.path, "scheduled");
    service.everySeconds = 5;
    ServiceProcesses services(self, temp.leasePath());
    std::ofstream trace;
    if (tracePath) {
        trace.open(tracePath);
        require(trace.good(), "could not open trace file");
        trace << "---- MODULE ManagedServiceTraceData ----\nTrace == <<\n";
    }
    auto sample = [&](const char* action) {
        if (!tracePath) return;
        const int count = starts(temp.path);
        const bool live = fs::exists(temp.path / "active") && !fixtureStopped(temp.path);
        const int groups = fs::exists(temp.path / "overlap") ? 2 : static_cast<int>(live);
        trace << (std::string(action) == "init" ? "" : ",\n")
              << "[op |-> \"" << action << "\", starts |-> " << count << ", groups |-> " << groups << "]";
    };
    sample("init");
    services.configure({service}, 0);
    sample("timer");
    for (int i = 0; i < 8; ++i) pump(services, 4999);
    sample("observe");
    require(starts(temp.path) == 0, "periodic service ran before first interval");
    sample("due");
    require(eventually([&] { services.tick(5000); return starts(temp.path) == 1; }), "periodic first run");
    sample("launch");
    for (int i = 1; i <= 12; ++i) pump(services, 5000 + i * 5000);
    sample("observe");
    require(starts(temp.path) == 1 && !fs::exists(temp.path / "overlap"), "periodic service overlapped");
    std::ofstream(temp.path / "release") << "done\n";
    require(eventually([&] {
        services.tick(65000);
        return fixtureStopped(temp.path) && services.status().find(" waiting\n") != std::string::npos;
    }), "supervisor did not collect the completed service");
    sample("exit");
    // The number the marker names is taken by a stranger's group, as after a helper killed before it cleared the
    // marker and its group ended (audit SWAP-20): it is not the service's, and the next run starts as due.
    Group stranger;
    markLease(temp.path, std::to_string(stranger.pid()) + ":1");
    sample("reuse");
    fs::remove(temp.path / "release");
    for (int i = 0; i < 8; ++i) pump(services, 69999);
    sample("observe");
    require(starts(temp.path) == 1, "periodic service restarted before the completion interval");
    sample("due");
    require(eventually([&] { services.tick(70000); return starts(temp.path) >= 2; }),
            "periodic service did not run again after completion");
    sample("launch");
    sample("off");
    services.stop();
    sample("exit");
    if (tracePath) {
        trace << "\n>>\n====\n";
        trace.close();
        require(!trace.fail(), "could not write trace file");
    }
}

// The service's own group from an earlier run, still present under its lease marker (audit SWAP-20): the service is
// wedged, never started beside it, and says so in its status; once the group has ended, a reload starts it at once.
void wedged(const std::string& self) {
    Temp temp;
    Group earlier;
    markLease(temp.path, std::to_string(earlier.pid()));
    ServiceProcesses services(self, temp.leasePath());
    constexpr std::uint64_t now = 10000;
    const auto service = spec(self, temp.path, "holding");
    services.configure({service}, now);
    require(eventually([&] { services.tick(now); return services.status() == "service fixture wedged\n"; }),
            "a service behind its earlier group was not shown wedged");
    for (int i = 0; i < 10; ++i) pump(services, now);
    require(starts(temp.path) == 0 && services.status() == "service fixture wedged\n",
            "a wedged service started beside its earlier group");
    earlier.stop();
    services.configure({service}, now);
    require(eventually([&] { services.tick(now); return starts(temp.path) == 1; }),
            "a reload did not start the service once its earlier group had ended");
    require(eventually([&] { services.tick(now); return services.status() == "service fixture running\n"; }),
            "the service started after its wedge was not shown running");
    std::ofstream(temp.path / "release") << "done\n";
    services.stop();
}

void scheduledHandoff(const std::string& self) {
    Temp temp;
    auto service = spec(self, temp.path, "scheduled");
    service.everySeconds = 1;
    {
        ServiceProcesses first(self, temp.leasePath());
        first.configure({service}, 0);
        require(first.waitMs(0) > 0, "new schedule had no initial deadline");
        // The first due record is installed with link(), then its temporary
        // name is unlinked. Restore both links left by a crash between them.
        const auto due = temp.path / "service-leases" / "fixture.due";
        fs::create_hard_link(due, due.string() + ".32767");
    }
    // No server was running when the first interval expired. A fresh manager
    // must see that deadline immediately, even with its own new monotonic clock.
    std::this_thread::sleep_for(1100ms);
    constexpr std::uint64_t now = 10000;
    ServiceProcesses stale(self, temp.leasePath());
    stale.configure({service}, now);
    require(stale.waitMs(now) == 0, "handoff reset the first scheduled deadline");
    {
        ServiceProcesses active(self, temp.leasePath());
        active.configure({service}, now);
        require(eventually([&] { active.tick(now); return starts(temp.path) == 1; }),
                "restored deadline never launched its service");
        active.stop();
    }
    // Both managers had read the same due period. The first already dispatched
    // and stopped; its process group and flock have gone. The durable claim
    // alone must keep a delayed second manager from running this interval again.
    stale.tick(now);
    require(stale.status().find(" starting\n") != std::string::npos, "second manager did not attempt the stale claim");
    require(eventually([&] {
        stale.tick(now);
        return stale.status().find(" waiting\n") != std::string::npos;
    }), "second manager failed to defer its stale claim");
    require(starts(temp.path) == 1 && !fs::exists(temp.path / "overlap"), "claimed interval ran twice");
}

class OwnedChild {
public:
    explicit OwnedChild(pid_t child) : child_(child) {}
    ~OwnedChild() { stop(); }
    void stop() {
        if (child_ <= 0) return;
        ::kill(child_, SIGKILL);
        while (::waitpid(child_, nullptr, 0) < 0 && errno == EINTR) {}
        child_ = -1;
    }
private:
    pid_t child_;
};

void abruptExit(const std::string& self) {
    Temp temp;
    const pid_t child = ::fork();
    require(child >= 0, "could not fork fixture owner");
    if (child == 0) {
        ServiceProcesses owner(self, temp.leasePath());
        owner.configure({spec(self, temp.path, "descendant")}, 10000);
        for (;;) pump(owner, 10000);
    }
    OwnedChild owner(child);
    require(eventually([&] { return starts(temp.path) == 1; }), "old service failed to start");
    owner.stop();
    ServiceProcesses replacement(self, temp.leasePath());
    std::uint64_t now = 30000;
    replacement.configure({spec(self, temp.path, "holding")}, now);
    require(eventually([&] {
        // Speed up restart backoff. The orphan still has to be killed and reaped on the actual clock.
        now += 500;
        replacement.tick(now);
        return contents(temp.path / "starts").find("holding") != std::string::npos;
    }, 8000ms), "replacement failed to take over after owner crash");
    require(!fs::exists(temp.path / "overlap"), "replacement overlapped with the previous service's descendant");
    replacement.stop();
}
} // namespace

int main(int argc, char** argv) {
    // The server starts its own processes as `<program> server <verb>` (server/home.h serverCommand): this test
    // program stands in for the one program, so it takes the server word as nexus does.
    if (argc > 2 && std::string(argv[1]) == "server") {
        argv[1] = argv[0];
        ++argv;
        --argc;
    }
    if (argc > 1 && std::string(argv[1]) == "service-child") {
        if (std::getenv("NEXUS_FIXTURE_VALUE")) return 74;  // service settings apply only to its own executable
        return nexus::server::runServiceChild(argc, argv);
    }
    if (argc == 5 && std::string(argv[1]) == "fixture") return fixture(argv[2], argv[3], argv[4]);
    try {
        const bool trace = argc == 3 && std::string(argv[1]) == "--trace";
        require(argc == 1 || trace, "usage: service_process_functional [--trace FILE]");
        require(::setenv("NEXUS_TEST_PARENT_ONLY", "private-to-parent", 1) == 0, "could not set parent fixture environment");
        const auto self = fs::canonical(argv[0]).string();
        if (trace) {
            scheduled(self, argv[2]);
            return 0;
        }
        rotation();
        inheritedOutput();
        legacyAge();
        detachedOutput(self);
        keepAlive(self);
        scheduled(self);
        scheduledHandoff(self);
        abruptExit(self);
        wedged(self);
    } catch (const std::exception& error) {
        std::cerr << "service_process_functional: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
