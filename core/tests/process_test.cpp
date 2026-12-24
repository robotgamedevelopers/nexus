// Functional tests of Process (core/platform): real children (copies of this program, children.h), their exit
// status, the group kill reaching a grandchild, no zombie after a drop, exactly the descriptors named, the lock across
// processes and never inherited, and every refusal. Real processes and a little real time (waiting for a killed
// grandchild to be gone), so not a unit test.
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

#include "check.h"
#include "children.h"

#if !defined(_WIN32)
#include <signal.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace nexus::core::platform;
namespace fs = std::filesystem;

namespace {

void phase(const char* name) {
    std::printf("-- %s\n", name);
    std::fflush(stdout);
}

std::string self;

struct Child {
    Process process;
    Handle input;   // the parent's end of the child's standard input
    Handle output;  // the parent's end of the child's standard output
};

Status start(const std::vector<std::string>& args, Child& child, SpawnOptions options = {}) {
    Handle in_child, out_child;
    Status s = local_pair(child.input, in_child);
    if (s.ok()) s = local_pair(child.output, out_child);
    if (!s.ok()) return s;
    options.argv = {self, "child"};
    options.argv.insert(options.argv.end(), args.begin(), args.end());
    options.handles.push_back({0, in_child.get()});
    options.handles.push_back({1, out_child.get()});
    return Process::spawn(options, child.process);
}

std::string read_all(const Handle& h) {
    std::string out;
    char buffer[256];
    for (;;) {
        std::size_t got = 0;
        if (!read_some(h, buffer, sizeof buffer, got).ok() || got == 0) break;
        out.append(buffer, got);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

std::string read_line(const Handle& h) {
    std::string out;
    char c;
    std::size_t got = 0;
    while (read_some(h, &c, 1, got).ok() && got == 1 && c != '\n') {
        if (c != '\r') out += c;
    }
    return out;
}

bool gone(std::int64_t pid) {
    for (int i = 0; i < 1000; ++i) {
#if defined(_WIN32)
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
        if (h == nullptr) return true;
        DWORD r = WaitForSingleObject(h, 0);
        CloseHandle(h);
        if (r == WAIT_OBJECT_0) return true;
#else
        if (::kill(static_cast<pid_t>(pid), 0) != 0 && errno == ESRCH) return true;
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

void exit_status() {
    Child c;
    CHECK_OK(start({"exit", "7"}, c));
    CHECK(c.process.running() && c.process.pid() > 0);
    ExitStatus status;
    CHECK_OK(c.process.wait(status));
    CHECK(!status.signaled && status.code == 7);
    CHECK(!c.process.running());
    // Reaped: the child is no longer ours.
    bool ended = false;
    CHECK_REFUSED(c.process.wait(status), Code::closed);
    CHECK_REFUSED(c.process.poll(ended, status), Code::closed);
    CHECK_REFUSED(c.process.kill_group(), Code::closed);
}

void poll_and_end() {
    Child c;
    CHECK_OK(start({"wait-exit", "5"}, c));
    bool ended = true;
    ExitStatus status;
    CHECK_OK(c.process.poll(ended, status));
    CHECK(!ended);
    c.input.reset();  // the child reads to the end of its input, then exits
    for (int i = 0; i < 1000 && !ended; ++i) {
        CHECK_OK(c.process.poll(ended, status));
        if (!ended) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(ended && !status.signaled && status.code == 5);
    CHECK(!c.process.running());
}

void kill_group() {
    Child c;
    CHECK_OK(start({"wait-exit", "0"}, c));
    CHECK_OK(c.process.kill_group());
    ExitStatus status;
    CHECK_OK(c.process.wait(status));
#if defined(_WIN32)
    CHECK(status.signaled && status.code == 1);
#else
    CHECK(status.signaled && status.code == SIGKILL);
#endif

    // The group: a grandchild that would never end on its own ends with it.
    Child g;
    CHECK_OK(start({"group"}, g));
    std::int64_t grandchild = std::atoll(read_line(g.output).c_str());
    CHECK(grandchild > 0);
    CHECK_OK(g.process.kill_group());
    CHECK_OK(g.process.wait(status));
    CHECK(status.signaled);
    CHECK(gone(grandchild));

    // A child that already exited into a zombie before kill_group (without polling/waiting first): on macOS/XNU,
    // kill(-pgid, SIGKILL) returns EPERM when only a zombie remains in the group; kill_group and wait must succeed.
    Child z;
    CHECK_OK(start({"exit", "7"}, z));
    CHECK(read_all(z.output).empty());
#if defined(_WIN32)
    HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(z.process.pid()));
    CHECK(proc != nullptr);
    CHECK(WaitForSingleObject(proc, 5000) == WAIT_OBJECT_0);
    CloseHandle(proc);
#else
    for (int i = 0; i < 1000; ++i) {
        siginfo_t si = {};
        if (::waitid(P_PID, static_cast<id_t>(z.process.pid()), &si, WEXITED | WNOHANG | WNOWAIT) == 0 &&
            si.si_pid == static_cast<pid_t>(z.process.pid())) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
#endif
    CHECK_OK(z.process.kill_group());
    CHECK_OK(z.process.wait(status));
    CHECK(!status.signaled && status.code == 7);

    // Rapid exit vs kill_group race (exercises mid-exit P_LEXIT EPERM on XNU as well as SZOMB).
    for (int i = 0; i < 100; ++i) {
        Child r;
        CHECK_OK(start({"exit", "0"}, r));
        CHECK_OK(r.process.kill_group());
        CHECK_OK(r.process.wait(status));
    }
}

// A child that left its group (setpgid into its parent's) is still killed by kill_group, and a drop of it ends (it once waited forever:
// the group's kill missed the child, CoreReap's "grouponly" witness).
void left_group() {
    ExitStatus status;
    Child c;
    CHECK_OK(start({"leave"}, c));
    CHECK(read_line(c.output) == "left");
    CHECK_OK(c.process.kill_group());
    CHECK_OK(c.process.wait(status));
    CHECK(status.signaled);

    Child d;
    CHECK_OK(start({"leave"}, d));
    CHECK(read_line(d.output) == "left");
    std::int64_t pid = d.process.pid();
    d.process = Process();  // kill and reap: returns
    CHECK(!d.process.running());
    CHECK(gone(pid));
}

#if !defined(_WIN32)
// Each child leads a group of its own once spawn returns, on the fork path too (macOS takes it for a descriptor
// limit): the parent alone sets the group while the child waits at a gate before exec (internal.h).
void own_group() {
    for (int i = 0; i < 50; ++i) {
        SpawnOptions options;
        if (i % 2 == 1) options.limits.max_open_files = 256;
        Child c;
        CHECK_OK(start({"wait-exit", "0"}, c, options));
        const pid_t pid = static_cast<pid_t>(c.process.pid());
        CHECK(pid > 0 && ::getpgid(pid) == pid);
        c.input.reset();  // the child reads to the end of its input, then exits
        ExitStatus status;
        CHECK_OK(c.process.wait(status));
        CHECK(!status.signaled && status.code == 0);
    }
}
#endif

// Dropped unreaped: killed and reaped, no zombie left.
void drop_reaps() {
    std::int64_t pid = 0;
#if defined(_WIN32)
    HANDLE watch = nullptr;
#endif
    {
        Child c;
        CHECK_OK(start({"wait-exit", "0"}, c));
        pid = c.process.pid();
#if defined(_WIN32)
        watch = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
        CHECK(watch != nullptr);
#endif
    }
#if defined(_WIN32)
    CHECK(WaitForSingleObject(watch, 0) == WAIT_OBJECT_0);
    CloseHandle(watch);
#else
    int raw = 0;
    CHECK(::waitpid(static_cast<pid_t>(pid), &raw, WNOHANG) < 0 && errno == ECHILD);
#endif
    // Moved: the new owner has it, the old has nothing.
    Child c;
    CHECK_OK(start({"wait-exit", "4"}, c));
    Process moved = std::move(c.process);
    CHECK(moved.running() && !c.process.running());
    c.input.reset();
    ExitStatus status;
    CHECK_OK(moved.wait(status));
    CHECK(status.code == 4);
}

#if !defined(_WIN32)
void foreground_reap_lost() {
    SpawnOptions options;
    options.defer_reap = true;
    for (const bool use_poll : {false, true}) {
        Child c;
        CHECK_OK(start({"exit", "7"}, c, options));
        if (!c.process.running()) continue;

        const auto pid = static_cast<pid_t>(c.process.pid());
        int raw = 0;
        pid_t result;
        do {
            result = ::waitpid(pid, &raw, 0);
        } while (result < 0 && errno == EINTR);
        CHECK(result == pid && WIFEXITED(raw) && WEXITSTATUS(raw) == 7);
        if (result != pid) continue;

        bool ended = true;
        ExitStatus status{true, 42};
        const Status lost = use_poll ? c.process.poll(ended, status) : c.process.wait(status);
        CHECK_REFUSED(lost, Code::os);
        CHECK(lost.os_error == ECHILD);
        CHECK(!use_poll || !ended);
        CHECK(status.signaled && status.code == 42);
        CHECK(!c.process.running());
        CHECK_REFUSED(c.process.poll(ended, status), Code::closed);
        CHECK_REFUSED(c.process.wait(status), Code::closed);
        CHECK_REFUSED(c.process.soft_terminate(), Code::closed);
        CHECK_REFUSED(c.process.kill_group(), Code::closed);
    }
}

void deferred_reap_isolated() {
    Child retained;
    CHECK_OK(start({"exit", "17"}, retained));
    if (!retained.process.running()) return;

    // Leave an exited child available to the reaper while it handles a different PID.
    const auto retained_pid = static_cast<pid_t>(retained.process.pid());
    siginfo_t info{};
    int result;
    do {
        result = ::waitid(P_PID, static_cast<id_t>(retained_pid), &info, WEXITED | WNOWAIT);
    } while (result < 0 && errno == EINTR);
    CHECK(result == 0 && info.si_pid == retained_pid);
    if (result != 0 || info.si_pid != retained_pid) return;

    SpawnOptions options;
    options.defer_reap = true;
    Child deferred;
    CHECK_OK(start({"wait-exit", "0"}, deferred, options));
    if (!deferred.process.running()) return;

    const auto deferred_pid = static_cast<id_t>(deferred.process.pid());
    CHECK_OK(deferred.process.kill_group());
    deferred.process.abandon_unreaped();
    CHECK(!deferred.process.running());
    bool collected = false;
    for (int i = 0; i < 1000; ++i) {
        siginfo_t deferred_info{};
        const int observed = ::waitid(P_PID, deferred_pid, &deferred_info, WEXITED | WNOHANG | WNOWAIT);
        if (observed < 0 && errno != EINTR) {
            collected = errno == ECHILD;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(collected);

    ExitStatus status;
    CHECK_OK(retained.process.wait(status));
    CHECK(!status.signaled && status.code == 17);
}
#endif

void environment_and_directory() {
    Child c;
    SpawnOptions own;
    own.inherit_environment = false;
    own.environment = {"CORE_TEST_VALUE=only this"};
    CHECK_OK(start({"env", "CORE_TEST_VALUE"}, c, own));
    CHECK(read_all(c.output) == "only this");
#if defined(_WIN32)
    _putenv_s("CORE_TEST_INHERITED", "from the parent");
#else
    ::setenv("CORE_TEST_INHERITED", "from the parent", 1);
#endif
    Child d;
    CHECK_OK(start({"env", "CORE_TEST_INHERITED"}, d));
    CHECK(read_all(d.output) == "from the parent");
    Child e;
    CHECK_OK(start({"env", "CORE_TEST_INHERITED"}, e, own));
    CHECK(read_all(e.output) == "<unset>");

    fs::create_directories("work/elsewhere");
    Child f;
    SpawnOptions there;
    there.directory = fs::absolute("work/elsewhere").string();
    CHECK_OK(start({"cwd"}, f, there));
    CHECK(fs::equivalent(read_all(f.output), "work/elsewhere"));

    std::string env_val;
    CHECK(environment_value("CORE_TEST_INHERITED", env_val) && env_val == "from the parent");
    CHECK(!environment_value("CORE_TEST_NO_SUCH_VAR_XYZ", env_val) && env_val.empty());
    CHECK(!environment_value("BAD=KEY", env_val));
    const std::vector<std::string> entries = environment_entries();
    CHECK(std::find(entries.begin(), entries.end(), "CORE_TEST_INHERITED=from the parent") != entries.end());
#if defined(_WIN32)
    CHECK(process_group_id() == 0);
#else
    CHECK(process_group_id() > 0);
#endif
}

#if !defined(_WIN32)
// The child gets exactly the descriptors named, even ones the parent left open without close-on-exec, and a swap of
// two numbers lands each on the other.
void exact_descriptors() {
    int stray = ::open("work/stray", O_WRONLY | O_CREAT, 0600);  // no O_CLOEXEC: inheritable, were it not closed
    CHECK(stray >= 0);
    Child c;
    Handle in_child, out_child;
    CHECK_OK(local_pair(c.output, out_child));
    SpawnOptions options;
    options.argv = {self, "child", "fds"};
    options.handles = {{1, out_child.get()}};
    CHECK_OK(Process::spawn(options, c.process));
    out_child.reset();
    CHECK(read_all(c.output) == "1");
    ::close(stray);

    std::ofstream("work/a") << "file a";
    std::ofstream("work/b") << "file b";
    int a = ::open("work/a", O_RDONLY | O_CLOEXEC), b = ::open("work/b", O_RDONLY | O_CLOEXEC);
    CHECK(a >= 0 && b >= 0);
    Child d;
    CHECK_OK(local_pair(d.output, out_child));
    options.argv = {self, "child", "read-fd", std::to_string(a)};
    options.handles = {{1, out_child.get()}, {a, b}, {b, a}};
    CHECK_OK(Process::spawn(options, d.process));
    out_child.reset();
    CHECK(read_all(d.output) == "file b");
    ::close(a);
    ::close(b);
}
#endif

// The lock across processes: a child finds it busy; a child spawned while it is held does not inherit it, so the
// holder's death frees it at once.
void lock_across_processes() {
    Lock held;
    CHECK_OK(Lock::try_acquire("work/lock", held));
    Child busy;
    CHECK_OK(start({"lock", "work/lock"}, busy));
    ExitStatus status;
    CHECK_OK(busy.process.wait(status));
    CHECK(status.code == 3);

    Child bystander;  // alive across the holder's death
    CHECK_OK(start({"wait-exit", "0"}, bystander));
    held.abandon_for_test();
    Child taker;
    CHECK_OK(start({"lock", "work/lock"}, taker));
    CHECK_OK(taker.process.wait(status));
    CHECK(status.code == 0);
    bystander.input.reset();
    CHECK_OK(bystander.process.wait(status));
}

void refusals() {
    Process p;
    SpawnOptions o;
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    o.argv = {"child"};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    o.argv = {self, std::string("a\0b", 3)};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
#if defined(_WIN32)
    o.argv = {"C:\\no\\such\\program.exe"};
#else
    o.argv = {"/no/such/program"};
#endif
    CHECK_REFUSED(Process::spawn(o, p), Code::not_found);
    o.argv = {self, "child", "exit", "0"};
    o.directory = fs::absolute("work/no/such/directory").string();
    CHECK_REFUSED(Process::spawn(o, p), Code::not_found);
    o.directory.clear();
    o.inherit_environment = false;
    o.environment = {"NO_EQUALS_SIGN"};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    o.inherit_environment = true;
    o.environment.clear();
    Handle a, b;
    CHECK_OK(local_pair(a, b));
    o.handles = {{-1, a.get()}};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    o.handles = {{1, a.get()}, {1, b.get()}};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    o.handles = {{1, invalid_handle}};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
#if defined(_WIN32)
    o.handles = {{3, a.get()}};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    // local_pair's `a` is overlapped: a child's runtime cannot use it.
    o.argv = {self, "child", "exit", "0"};
    o.handles = {{1, a.get()}};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    // An image the OS cannot load is refused at once. (The OS's message box for it once held this call until the
    // test's time ran out, under ctest.)
    std::ofstream("work/not-a-program.exe") << "text";
    o.handles.clear();
    o.argv = {fs::absolute("work/not-a-program.exe").string()};
    CHECK_REFUSED(Process::spawn(o, p), Code::os);
    o.argv = {self, "child", "exit", "0"};
#else
    o.handles = {{1, 987654}};
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
#endif
    // A program the OS will not run: a directory.
    o.handles.clear();
    fs::create_directories("work/a-directory");
    o.argv = {fs::absolute("work/a-directory").string()};
    CHECK_REFUSED(Process::spawn(o, p), Code::os);
    CHECK(!p.running());
#if !defined(_WIN32)
    // SIGCHLD ignored, or SA_NOCLDWAIT: the OS would reap the child behind the Process's back.
    o.argv = {self, "child", "exit", "0"};
    struct sigaction before, ignore;
    std::memset(&ignore, 0, sizeof ignore);
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    CHECK(::sigaction(SIGCHLD, &ignore, &before) == 0);
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    struct sigaction nowait = before;
    nowait.sa_flags |= SA_NOCLDWAIT;
    CHECK(::sigaction(SIGCHLD, &nowait, nullptr) == 0);
    CHECK_REFUSED(Process::spawn(o, p), Code::invalid);
    CHECK(::sigaction(SIGCHLD, &before, nullptr) == 0);
    CHECK_OK(Process::spawn(o, p));
    ExitStatus status_after_restore;
    CHECK_OK(p.wait(status_after_restore));
#endif
    // Never spawned: nothing to poll, wait on or kill.
    ExitStatus status;
    bool ended = false;
    CHECK_REFUSED(p.wait(status), Code::closed);
    CHECK_REFUSED(p.poll(ended, status), Code::closed);
    CHECK_REFUSED(p.kill_group(), Code::closed);
}

#if !defined(_WIN32)
volatile std::sig_atomic_t g_usr1_hits = 0;
void on_usr1(int) { ++g_usr1_hits; }

void read_file_eintr_retry() {
    Handle r_sock, w_sock;
    CHECK_OK(local_pair(r_sock, w_sock));
    struct sigaction sa{}, old_sa{};
    sa.sa_handler = on_usr1;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;  // Ensure SA_RESTART is clear so recv/recvmsg returns EINTR
    CHECK(::sigaction(SIGUSR1, &sa, &old_sa) == 0);
    g_usr1_hits = 0;
    pid_t pid = ::fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        r_sock.reset();
        struct timespec ts{0, 3000000};
        ::nanosleep(&ts, nullptr);
        ::kill(::getppid(), SIGUSR1);
        ::nanosleep(&ts, nullptr);
        const char msg[] = "eintr-ok";
        (void)write_all(w_sock, msg, sizeof(msg) - 1);
        w_sock.reset();
        ::_exit(0);
    }
    w_sock.reset();
    char buf[32] = {};
    std::string out;
    Status rs;
    for (;;) {
        std::size_t got = 0;
        rs = read_some(r_sock, buf, sizeof buf, got);
        if (!rs.ok() || got == 0) break;
        out.append(buf, got);
    }
    int raw = 0;
    while (::waitpid(pid, &raw, 0) < 0 && errno == EINTR) {}
    ::sigaction(SIGUSR1, &old_sa, nullptr);
    CHECK_OK(rs);
    CHECK(g_usr1_hits >= 1);
    CHECK(out == "eintr-ok");
}
#endif

}  // namespace

int main(int argc, char** argv) {
    int child = children::run(argc, argv);
    if (child >= 0) return child;
    CHECK_OK(self_path(self));
    CHECK(fs::exists(self));
    fs::remove_all("work");
    fs::create_directories("work");
    phase("exit_status");
    exit_status();
    phase("poll_and_end");
    poll_and_end();
    phase("kill_group");
    kill_group();
    phase("left_group");
    left_group();
    phase("drop_reaps");
    drop_reaps();
#if !defined(_WIN32)
    phase("own_group");
    own_group();
    phase("foreground_reap_lost");
    foreground_reap_lost();
    phase("deferred_reap_isolated");
    deferred_reap_isolated();
#endif
    phase("environment_and_directory");
    environment_and_directory();
#if !defined(_WIN32)
    phase("exact_descriptors");
    exact_descriptors();
    phase("read_file_eintr_retry");
    read_file_eintr_retry();
#endif
    phase("lock_across_processes");
    lock_across_processes();
    phase("refusals");
    refusals();
    fs::remove_all("work");
    return check::finish("core_process_test");
}
