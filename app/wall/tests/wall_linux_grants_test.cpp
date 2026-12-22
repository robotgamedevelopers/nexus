// The Linux wall's two system grants v1 #1823 hardened (tools/sandbox/rules.go at v1.0.80, buildRuleset and
// resolverFileOf; its tests TestRulesetGrants, TestRulesetResolverDirectory, TestRulesetShmNoExecute and
// TestRulesetResolverFileNarrowedAndNetDeny):
//   - /dev/shm is writable by name, never listed and never executable;
//   - /etc/resolv.conf, when it resolves outside every system root, is granted as that one file, to read only, never
//     its directory, and not at all when the wall resolves no names (v1's --net-deny).
// The plan checks run on every host. The live checks (Linux, functional: they need Landlock, /dev/shm and fork) put
// the plan on a real child: a program in /dev/shm does not run, and a sibling of the resolved resolver file is not
// read.
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "check.h"
#include "internal.h"
#include "wall.h"

#if defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace nexus::app::wall;
namespace fs = std::filesystem;

namespace {

// Landlock's access bits (uapi/linux/landlock.h), as v1's rules.go names them.
constexpr std::uint64_t kExecute = 1ull << 0;
constexpr std::uint64_t kReadFile = 1ull << 2;
constexpr std::uint64_t kReadDir = 1ull << 3;

struct Fixture {
    std::string base;
    WallPolicySpec spec;
};

Fixture make_fixture(const std::string& name) {
    Fixture f;
    fs::remove_all(name);
    fs::create_directories(name + "/person/ai_one");
    fs::create_directories(name + "/tmp");
    f.base = fs::canonical(name).generic_string();
    f.spec.role = SeatRole::ai;
    f.spec.login_home = f.base + "/person";
    f.spec.ai_home = f.base + "/person/ai_one";
    f.spec.tmp_dir = f.base + "/tmp";
    f.spec.cwd = f.spec.ai_home;
    f.spec.preflight_command = false;
    f.spec.argv = {"/bin/sh"};
    return f;
}

HostCapabilities linux_host(const std::string& resolver_file) {
    HostCapabilities h;
    h.os = TargetOS::linux_os;
    h.arch = CpuArch::x86_64;
    h.landlock_available = true;
    h.landlock_abi = 6;
    h.seccomp_available = true;
    h.resolver_file = resolver_file;
    return h;
}

const LandlockRule* find_rule(const WallPlan& p, const std::string& path) {
    for (const LandlockRule& r : p.linux_plan.rules) {
        if (r.path == path) return &r;
    }
    return nullptr;
}

std::size_t count_rules(const WallPlan& p, const std::string& path) {
    std::size_t n = 0;
    for (const LandlockRule& r : p.linux_plan.rules) {
        if (r.path == path) ++n;
    }
    return n;
}

// v1 TestRulesetGrants (its /dev/shm part) and TestRulesetShmNoExecute.
void test_shm_never_listed_never_executed(const Fixture& f) {
    for (int abi : {4, 5, 6}) {
        HostCapabilities h = linux_host("");
        h.landlock_abi = abi;
        const WallPlan p = build_plan(f.spec, h);
        CHECK_DETAIL(p.ok(), p.refusals.empty() ? "" : p.refusals.front().detail);
        const LandlockRule* r = find_rule(p, "/dev/shm");
        CHECK(r != nullptr);
        if (r == nullptr) continue;
        CHECK(r->access == (p.linux_plan.handled_fs & ~(kReadDir | kExecute)));
        CHECK((r->access & kExecute) == 0);
        CHECK((r->access & kReadDir) == 0);
        CHECK((r->access & kReadFile) != 0);  // still writable and readable by name
        CHECK(!r->must);                      // skipped if absent
    }
}

// v1 TestRulesetResolverDirectory and TestRulesetResolverFileNarrowedAndNetDeny.
void test_resolver_file_alone(const Fixture& f) {
    WallPolicySpec open = f.spec;
    open.net_deny = false;

    // A link into /run grants /run/resolv.conf to read, and never /run.
    {
        const WallPlan p = build_plan(open, linux_host("/run/resolv.conf"));
        CHECK(p.ok());
        const LandlockRule* r = find_rule(p, "/run/resolv.conf");
        CHECK(r != nullptr && r->access == kReadFile && !r->must);
        CHECK(find_rule(p, "/run") == nullptr);
    }
    // WSL's link: the file, not /mnt/wsl.
    {
        const WallPlan p = build_plan(open, linux_host("/mnt/wsl/resolv.conf"));
        CHECK(p.ok());
        const LandlockRule* r = find_rule(p, "/mnt/wsl/resolv.conf");
        CHECK(r != nullptr && r->access == kReadFile);
        CHECK(find_rule(p, "/mnt/wsl") == nullptr);
    }
    // Under a system root the root already covers it: no rule of its own (v1: !underAny(resolverFile, roots)).
    {
        const WallPlan p = build_plan(open, linux_host("/run/systemd/resolve/stub-resolv.conf"));
        CHECK(p.ok());
        CHECK(count_rules(p, "/run/systemd/resolve/stub-resolv.conf") == 0);
        const WallPlan e = build_plan(open, linux_host("/etc/resolv.conf"));
        CHECK(e.ok());
        CHECK(count_rules(e, "/etc/resolv.conf") == 0);
    }
    // No resolver file found: nothing added.
    {
        const WallPlan with = build_plan(open, linux_host("/run/resolv.conf"));
        const WallPlan without = build_plan(open, linux_host(""));
        CHECK(with.ok() && without.ok());
        CHECK(with.linux_plan.rules.size() == without.linux_plan.rules.size() + 1);
    }
    // A wall that resolves no names (net_deny, no egress ports: v1's --net-deny) gets no resolver grant at all.
    {
        WallPolicySpec closed = f.spec;
        closed.net_deny = true;
        const WallPlan p = build_plan(closed, linux_host("/run/resolv.conf"));
        CHECK(p.ok());
        CHECK(find_rule(p, "/run/resolv.conf") == nullptr);
        CHECK(find_rule(p, "/run") == nullptr);
    }
    // A walled driver's egress ports are v1's --net-tcp, which v1 runs without --net-deny: it resolves names, so it
    // keeps the one file.
    {
        WallPolicySpec driver = f.spec;
        driver.net_deny = true;
        driver.net_egress_tcp = {443};
        const WallPlan p = build_plan(driver, linux_host("/run/resolv.conf"));
        CHECK_DETAIL(p.ok(), p.refusals.empty() ? "" : p.refusals.front().detail);
        const LandlockRule* r = find_rule(p, "/run/resolv.conf");
        CHECK(r != nullptr && r->access == kReadFile);
        CHECK(find_rule(p, "/run") == nullptr);
    }
}

#if defined(__linux__)

void write_file(const std::string& path, const std::string& data, mode_t mode) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(::write(fd, data.data(), data.size()) == static_cast<ssize_t>(data.size()));
    ::close(fd);
}

bool copy_executable(const std::string& from, int to_fd) {
    const int in = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    char buf[65536];
    bool ok = true;
    for (;;) {
        const ssize_t n = ::read(in, buf, sizeof(buf));
        if (n == 0) break;
        if (n < 0 || ::write(to_fd, buf, static_cast<std::size_t>(n)) != n) {
            ok = false;
            break;
        }
    }
    ::close(in);
    return ok && ::fchmod(to_fd, 0700) == 0;
}

int wait_child(pid_t pid) {
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

// Child results: 0 done, 13 exec refused, 10 read refused, 12 listing refused, 20 the wall did not go up.
enum class Op { exec, read, readdir };

int in_wall(const WallPlan& plan, Op op, const std::string& target) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        const int devnull = ::open("/dev/null", O_WRONLY);
        if (plan.linux_plan.rules.empty() || !detail::apply_kernel_wall_in_child(plan, devnull)) ::_exit(20);
        if (op == Op::exec) {
            char* const argv[] = {const_cast<char*>(target.c_str()), nullptr};
            ::execv(target.c_str(), argv);
            ::_exit(13);
        }
        if (op == Op::read) {
            const int fd = ::open(target.c_str(), O_RDONLY);
            ::_exit(fd >= 0 ? 0 : 10);
        }
        DIR* d = ::opendir(target.c_str());
        ::_exit(d != nullptr ? 0 : 12);
    }
    return pid > 0 ? wait_child(pid) : -1;
}

int unwalled_exec(const std::string& target) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        char* const argv[] = {const_cast<char*>(target.c_str()), nullptr};
        ::execv(target.c_str(), argv);
        ::_exit(13);
    }
    return pid > 0 ? wait_child(pid) : -1;
}

// resolverFileOf: the link's resolved file, or "" when nothing resolves.
void test_resolver_file_of(const Fixture& f) {
    const std::string dir = f.base + "/resolv_target";
    fs::create_directories(dir);
    write_file(dir + "/resolv.conf", "nameserver 192.0.2.53\n", 0644);
    std::error_code ec;
    fs::create_symlink(dir + "/resolv.conf", f.base + "/etc_resolv.conf", ec);
    CHECK(!ec);
    CHECK(detail::resolver_file_of(f.base + "/etc_resolv.conf") == dir + "/resolv.conf");
    CHECK(detail::resolver_file_of(dir + "/resolv.conf") == dir + "/resolv.conf");
    CHECK(detail::resolver_file_of(f.base + "/no_such_resolv.conf").empty());
}

void test_live_shm_not_executable(const Fixture& f) {
    const HostCapabilities host = probe_host_wall();
    CHECK(host.landlock_available && host.landlock_abi >= 4 && host.seccomp_available);
    WallPolicySpec s = f.spec;
    s.net_deny = false;
    const WallPlan plan = build_plan(s, host);
    CHECK_DETAIL(plan.ok(), plan.refusals.empty() ? "" : plan.refusals.front().detail);
    const std::string program = fs::canonical("/bin/true").generic_string();

    // Control: the same program copied into the wall's own tmp dir runs inside the wall, so a refusal below is the
    // /dev/shm rule and not the probe.
    {
        const std::string own = f.spec.tmp_dir + "/true_copy";
        const int fd = ::open(own.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
        CHECK(fd >= 0 && copy_executable(program, fd));
        if (fd >= 0) ::close(fd);
        CHECK(in_wall(plan, Op::exec, own) == 0);
    }

    char name[] = "/dev/shm/nexus-wall-test-XXXXXX";
    const int fd = ::mkstemp(name);
    CHECK_DETAIL(fd >= 0, std::string("mkstemp in /dev/shm: ") + std::strerror(errno));
    if (fd < 0) return;
    const bool copied = copy_executable(program, fd);
    ::close(fd);
    CHECK(copied);
    const int outside = unwalled_exec(name);
    if (outside != 0) {
        // The host mounts /dev/shm noexec: the program is refused before the wall is asked. The plan check above
        // still holds the rule; say which this host proved.
        std::printf("app_wall_linux_grants: /dev/shm refuses exec outside the wall too (mount); the wall's rule is "
                    "checked by the plan only on this host\n");
    }
    CHECK(in_wall(plan, Op::exec, name) == 13);
    // Writing and reading an object by name still works inside the wall.
    CHECK(in_wall(plan, Op::read, name) == 0);
    ::unlink(name);
}

void test_live_resolver_sibling_not_read(const Fixture& f) {
    const std::string dir = f.base + "/resolv_target";
    write_file(dir + "/sibling.txt", "NOT_FOR_THE_WALL\n", 0644);
    CHECK(fs::exists(dir + "/sibling.txt"));
    HostCapabilities host = probe_host_wall();
    CHECK(host.landlock_available && host.landlock_abi >= 4 && host.seccomp_available);
    host.resolver_file = detail::resolver_file_of(f.base + "/etc_resolv.conf");
    CHECK(host.resolver_file == dir + "/resolv.conf");
    // The fixture lies outside every system root and every grant of the plan, or the checks below prove nothing.
    for (const std::string& root : linux_system_roots()) CHECK(dir.rfind(root + "/", 0) != 0);

    WallPolicySpec s = f.spec;
    s.net_deny = false;
    const WallPlan plan = build_plan(s, host);
    CHECK_DETAIL(plan.ok(), plan.refusals.empty() ? "" : plan.refusals.front().detail);
    CHECK(in_wall(plan, Op::read, dir + "/resolv.conf") == 0);   // the one file reads
    CHECK(in_wall(plan, Op::read, dir + "/sibling.txt") == 10);  // its sibling does not
    CHECK(in_wall(plan, Op::readdir, dir) == 12);                 // nor is its directory listed

    WallPolicySpec closed = f.spec;
    closed.net_deny = true;
    const WallPlan closed_plan = build_plan(closed, host);
    CHECK(closed_plan.ok());
    CHECK(in_wall(closed_plan, Op::read, dir + "/resolv.conf") == 10);  // no names resolved, no resolver file
}

#endif

}  // namespace

int main() {
    const Fixture f = make_fixture("wall_linux_grants_root");
    test_shm_never_listed_never_executed(f);
    test_resolver_file_alone(f);
#if defined(__linux__)
    test_resolver_file_of(f);
    test_live_shm_not_executable(f);
    test_live_resolver_sibling_not_read(f);
#endif
    fs::remove_all(f.base);
    return wall_check::finish("app_wall_linux_grants");
}
