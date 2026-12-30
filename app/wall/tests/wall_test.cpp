// Comprehensive unit tests + real kernel sandbox functional probes (macOS Seatbelt / Linux Landlock + seccomp-BPF)
// for Engine Layer A5 (app/wall/). Every refusal, command floor rule, Vault EnvArgvGuard, SSH stand-in/strip,
// push-guard, egress allow-list, sibling isolation, and OS kernel deny/allow is exercised on live processes.
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#if !defined(_WIN32)
#include <signal.h>
#endif
#include <string>
#include <vector>

#include "check.h"
#include "internal.h"
#include "wall.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#if defined(_WIN32)
#include <process.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

namespace {
struct ScopedUniqueTempDir {
    std::filesystem::path path;
    explicit ScopedUniqueTempDir(const char* prefix) {
        std::error_code ec;
        const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
#if !defined(_WIN32)
        std::string tmpl = (base / (std::string(prefix) + "-XXXXXX")).string();
        if (char* created = ::mkdtemp(tmpl.data())) {
            path = created;
            return;
        }
#endif
        static std::atomic<std::uint64_t> seq{0};
        const auto now = static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const auto pid = static_cast<std::uint64_t>(::_getpid());
#else
        const auto pid = static_cast<std::uint64_t>(::getpid());
#endif
        path = base / (std::string(prefix) + "-" + std::to_string(pid) + "-" +
                       std::to_string(now) + "-" + std::to_string(++seq));
        std::filesystem::create_directories(path, ec);
    }
    ~ScopedUniqueTempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    ScopedUniqueTempDir(const ScopedUniqueTempDir&) = delete;
    ScopedUniqueTempDir& operator=(const ScopedUniqueTempDir&) = delete;
};
}  // namespace


#if !defined(_WIN32)
#include <arpa/inet.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <sys/sysctl.h>
#endif
#endif

using namespace nexus::app::wall;
namespace fs = std::filesystem;

namespace {

std::string self_executable_path() {
#if defined(__APPLE__)
    char buf[PATH_MAX] = {};
    std::uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return {};
    char real[PATH_MAX] = {};
    return ::realpath(buf, real) ? std::string(real) : std::string(buf);
#elif defined(__linux__)
    char buf[PATH_MAX] = {};
    ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
    char real[PATH_MAX] = {};
    return ::realpath(buf, real) ? std::string(real) : std::string(buf);
#else
    return {};
#endif
}

std::string real_if_exists_for_test(const std::string& p) {
    std::error_code ec;
    const fs::path r = fs::canonical(p, ec);
    return ec ? p : r.generic_string();
}

bool contains_code(const std::vector<Refusal>& refusals, const std::string& code) {
    for (const Refusal& r : refusals) {
        if (r.code == code) return true;
    }
    return false;
}

bool any_detail_contains(const std::vector<Refusal>& refusals, const std::string& needle) {
    for (const Refusal& r : refusals) {
        if (r.detail.find(needle) != std::string::npos) return true;
    }
    return false;
}

#if defined(__APPLE__)
constexpr char kMappingFixtureFile[] = "nexus-wall-mapping-fixture.dylib";
constexpr int kMappingDenied = 31;

int load_mapping_fixture(const fs::path& directory) {
    const auto file = directory / kMappingFixtureFile;
    void* const library = ::dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        const char* const reason = ::dlerror();
        std::fprintf(stderr, "loading mapping fixture: %s\n", reason ? reason : "no detail");
        return kMappingDenied;
    }
    const auto fixture = reinterpret_cast<int (*)()>(::dlsym(library, "nexus_wall_mapping_fixture"));
    const bool loaded = fixture != nullptr && fixture() == 42;
    const int closed = ::dlclose(library);
    return loaded && closed == 0 ? 0 : 32;
}
#endif

int probe_child_main(int argc, char** argv) {
    if (argc < 3 || std::strcmp(argv[1], "--probe") != 0) return -1;
    const std::string mode = argv[2];
#if !defined(_WIN32)
    if (mode == "rw" && argc == 5) {
        for (int idx : {3, 4}) {
            int fd = ::open(argv[idx], O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd < 0) {
                std::printf("OPEN_WRITE_ERR=%d\n", errno);
                return 2;
            }
            const char msg[] = "ok-data";
            ssize_t wn = ::write(fd, msg, sizeof(msg) - 1);
            ::close(fd);
            if (wn != static_cast<ssize_t>(sizeof(msg) - 1)) return 3;

            int rfd = ::open(argv[idx], O_RDONLY);
            if (rfd < 0) {
                std::printf("OPEN_READ_ERR=%d\n", errno);
                return 4;
            }
            char buf[32]{};
            ssize_t rn = ::read(rfd, buf, sizeof(buf) - 1);
            ::close(rfd);
            if (rn <= 0 || std::strcmp(buf, "ok-data") != 0) return 5;
        }
        std::printf("RW_OK\n");
        return 0;
    }
    if (mode == "try-readdir" && argc == 4) {
        DIR* dp = ::opendir(argv[3]);
        if (dp != nullptr) {
            ::closedir(dp);
            std::printf("READDIR_OK\n");
            return 0;
        }
        std::printf("READDIR_ERRNO=%d\n", errno);
        return 12;
    }
    if (mode == "try-read" && argc == 4) {
        int fd = ::open(argv[3], O_RDONLY);
        if (fd >= 0) {
            char buf[64]{};
            ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
            ::close(fd);
            std::printf("READ_OK:%s\n", n > 0 ? buf : "");
            return 0;
        }
        std::printf("READ_ERRNO=%d\n", errno);
        return 10;
    }
#if defined(__APPLE__)
    if (mode == "read-procargs" && argc == 4) {
        // Another process's arguments and environment, as ps -E reads them.
        int mib[3] = {CTL_KERN, KERN_PROCARGS2, std::atoi(argv[3])};
        std::vector<char> buf(1024 * 1024);
        std::size_t len = buf.size();
        if (::sysctl(mib, 3, buf.data(), &len, nullptr, 0) == 0) {
            std::printf("PROCARGS_OK\n");
            return 0;
        }
        std::printf("PROCARGS_ERRNO=%d\n", errno);
        return 13;
    }
#endif
    if (mode == "check-fds" && argc == 5) {
        const int closed_fd = std::atoi(argv[3]);
        const int kept_fd = std::atoi(argv[4]);
        errno = 0;
        const int cfl = ::fcntl(closed_fd, F_GETFD);
        if (cfl != -1 || errno != EBADF) {
            std::printf("LEAKED_FD=%d\n", closed_fd);
            return 20;
        }
        const int kfl = ::fcntl(kept_fd, F_GETFD);
        if (kfl < 0) {
            std::printf("MISSING_DIAL_FD=%d\n", kept_fd);
            return 21;
        }
        std::printf("FDS_OK\n");
        return 0;
    }
    if (mode == "try-write" && argc == 4) {
        int fd = ::open(argv[3], O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd >= 0) {
            ::close(fd);
            std::printf("WRITE_OK\n");
            return 0;
        }
        std::printf("WRITE_ERRNO=%d\n", errno);
        return 11;
    }
    if (mode == "write-root-guard" && argc == 6) {
        const std::string w1 = argv[3];
        const std::string w2 = argv[4];
        const std::string core_dir = argv[5];
        const std::string f1 = w1 + "/inside_w1.txt";
        const std::string f2 = w2 + "/inside_w2.txt";
        int fd1 = ::open(f1.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd1 < 0) { std::printf("FAIL_CREATE_W1=%d\n", errno); return 31; }
        ::close(fd1);
        if (::unlink(f1.c_str()) != 0) { std::printf("FAIL_UNLINK_W1=%d\n", errno); return 32; }
        int fd2 = ::open(f2.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd2 < 0) { std::printf("FAIL_CREATE_W2=%d\n", errno); return 33; }
        ::close(fd2);
        if (::unlink(f2.c_str()) != 0) { std::printf("FAIL_UNLINK_W2=%d\n", errno); return 34; }
        const std::string bad_core = core_dir + "/pwn.txt";
        int cfd = ::open(bad_core.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (cfd >= 0) { ::close(cfd); std::printf("FAIL_CORE_WRITE_ALLOWED\n"); return 35; }
        if (::rmdir(w2.c_str()) == 0) { std::printf("FAIL_RMDIR_W2_ALLOWED\n"); return 36; }
        const std::string moved = w1 + "/moved_w2";
        if (::rename(w2.c_str(), moved.c_str()) == 0) { std::printf("FAIL_RENAME_W2_ALLOWED\n"); return 37; }
        std::printf("WRITE_ROOT_GUARD_OK\n");
        return 0;
    }
#if defined(__linux__)
    if (mode == "check-proc-pins") {
        char self_target[64]{};
        const ssize_t sn = ::readlink("/proc/self", self_target, sizeof(self_target) - 1);
        if (sn <= 0) { std::printf("FAIL_READLINK_PROC_SELF\n"); return 41; }
        self_target[sn] = '\0';
        const std::string want_self = std::string("/proc/") + self_target;
        bool has_self = false;
        bool has_cpu = false;
        bool has_mem = false;
        bool has_osrel = false;
        DIR* dp = ::opendir("/proc/self/fd");
        if (dp == nullptr) { std::printf("FAIL_OPENDIR_FD=%d\n", errno); return 42; }
        const int dfd = ::dirfd(dp);
        while (struct dirent* de = ::readdir(dp)) {
            if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
            const int fd = std::atoi(de->d_name);
            if (fd < 3 || fd == dfd) continue;
            const std::string lpath = std::string("/proc/self/fd/") + de->d_name;
            char targ[4096]{};
            const ssize_t tn = ::readlink(lpath.c_str(), targ, sizeof(targ) - 1);
            if (tn <= 0) continue;
            targ[tn] = '\0';
            const int fl = ::fcntl(fd, F_GETFL);
#ifdef O_PATH
            const bool is_opath = (fl >= 0) && ((fl & O_PATH) != 0);
#else
            const bool is_opath = (fl >= 0);
#endif
            if (!is_opath) continue;
            const std::string ts(targ);
            if (ts == want_self) has_self = true;
            else if (ts == "/proc/cpuinfo") has_cpu = true;
            else if (ts == "/proc/meminfo") has_mem = true;
            else if (ts == "/proc/sys/kernel/osrelease") has_osrel = true;
        }
        ::closedir(dp);
        if (!has_self || !has_cpu || !has_mem || !has_osrel) {
            std::printf("FAIL_PINS self=%d cpu=%d mem=%d osrel=%d\n",
                        has_self ? 1 : 0, has_cpu ? 1 : 0, has_mem ? 1 : 0, has_osrel ? 1 : 0);
            return 43;
        }
        std::printf("PROC_PINS_OK\n");
        return 0;
    }
#endif
#if defined(__APPLE__)
    if (mode == "load-mapping-fixture" && argc == 4) return load_mapping_fixture(argv[3]);
    if (mode == "mach-lookup" && argc == 4) {
        mach_port_t port = MACH_PORT_NULL;
        const kern_return_t kr = ::bootstrap_look_up(bootstrap_port, argv[3], &port);
        if (kr == KERN_SUCCESS) {
            ::mach_port_deallocate(mach_task_self(), port);
            std::printf("LOOKUP_OK\n");
            return 0;
        }
        std::printf("LOOKUP_KR=%d\n", static_cast<int>(kr));
        return 30;
    }
#endif
    if (mode == "env-check") {
        auto get = [](const char* k) -> const char* { return std::getenv(k) ? "SET" : "UNSET"; };
        std::printf("SSH_AUTH_SOCK=%s SSH_AGENT_PID=%s GIT_ASKPASS=%s SSH_ASKPASS=%s HOME=%s TMPDIR=%s\n",
                    get("SSH_AUTH_SOCK"), get("SSH_AGENT_PID"), get("GIT_ASKPASS"), get("SSH_ASKPASS"),
                    std::getenv("HOME") ? std::getenv("HOME") : "",
                    std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "");
        return 0;
    }
    if (mode == "tcp-connect" && argc == 4) {
        int port = std::atoi(argv[3]);
        int s = ::socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) {
            std::printf("SOCKET_ERRNO=%d\n", errno);
            return 20;
        }
        struct sockaddr_in sin{};
        sin.sin_family = AF_INET;
        sin.sin_port = htons(static_cast<uint16_t>(port));
        ::inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
        if (::connect(s, reinterpret_cast<struct sockaddr*>(&sin), sizeof(sin)) == 0) {
            ::close(s);
            std::printf("CONNECT_OK\n");
            return 0;
        }
        int e = errno;
        ::close(s);
        std::printf("CONNECT_ERRNO=%d\n", e);
        return 21;
    }
    if (mode == "udp-socket") {
        int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) {
            std::printf("UDP_ERRNO=%d\n", errno);
            return 22;
        }
        struct sockaddr_in sin{};
        sin.sin_family = AF_INET;
        sin.sin_port = htons(5353);
        ::inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
        int rc = ::connect(s, reinterpret_cast<struct sockaddr*>(&sin), sizeof(sin));
        int e = errno;
        ::close(s);
        if (rc == 0) {
            std::printf("UDP_OK\n");
            return 0;
        }
        std::printf("UDP_ERRNO=%d\n", e);
        return 23;
    }
    if (mode == "mptcp-socket") {
        int s = ::socket(AF_INET, SOCK_STREAM, 262 /* IPPROTO_MPTCP */);
        if (s < 0) {
            std::printf("MPTCP_ERRNO=%d\n", errno);
            return 24;
        }
        ::close(s);
        std::printf("MPTCP_OK\n");
        return 0;
    }
#endif
    return 99;
}

#if defined(__APPLE__)
void test_darwin_executable_mapping(const fs::path& library) {
    const ScopedUniqueTempDir scratch("nexus-wall-map");
    const fs::path login = scratch.path / "login";
    const fs::path seat = login / "seat";
    const fs::path denied_child = seat / "denied";
    const fs::path temporary = scratch.path / "tmp";
    const fs::path standins = scratch.path / "standins";
    const fs::path project = scratch.path / "project";
    const fs::path prohibited = scratch.path / "prohibited";
    for (const auto& directory : {denied_child, temporary, standins, project, prohibited}) {
        fs::create_directories(directory);
    }
    const bool standins_ready = write_ssh_stand_ins(standins.string()).ok;
    CHECK(standins_ready);
    if (!standins_ready) return;
    for (const auto& directory : {seat, project, denied_child, prohibited}) {
        fs::copy_file(library, directory / kMappingFixtureFile);
        const int baseline = load_mapping_fixture(directory);
        CHECK(baseline == 0);
        if (baseline != 0) return;
    }

    const std::string self = self_executable_path();
    CHECK(!self.empty());
    if (self.empty()) return;
    WallPolicySpec spec;
    spec.login_home = login.string();
    spec.ai_home = seat.string();
    spec.tmp_dir = temporary.string();
    spec.cwd = spec.ai_home;
    spec.extra_read_dirs = {fs::path(self).parent_path().string(), project.string()};
    spec.inner_deny_dirs = {denied_child.string()};
    spec.ssh_stand_in_dir = standins.string();
    const auto expect_mapping = [&](const fs::path& directory, int expected) {
        spec.argv = {self, "--probe", "load-mapping-fixture", directory.string()};
        const auto result = run_walled(spec);
        CHECK_DETAIL(result.launched && result.exit_code == expected,
                     directory.filename().string() + ": " + result.stderr_text);
    };
    expect_mapping(seat, 0);
    expect_mapping(project, 0);
    expect_mapping(denied_child, kMappingDenied);
    expect_mapping(prohibited, kMappingDenied);
}
#endif

void write_file_str(const std::string& path, const std::string& data, int mode = 0600) {
#if !defined(_WIN32)
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, static_cast<mode_t>(mode));
    if (fd >= 0) {
        if (::write(fd, data.data(), data.size()) < 0) {}
        ::close(fd);
    }
#else
    (void)path;
    (void)data;
    (void)mode;
#endif
}

void test_wall_floor_and_command_preflight(const std::string& base) {
    std::printf("-- wallFloor & command pre-flight root-walk checks\n");
    const std::string login_home = base + "/alice";
    const std::string ai_home = login_home + "/workspaces/emma";
    const std::string tmp_dir = base + "/tmp_emma";
    const std::string sdk = base + "/sdk";
    const std::string nx_builds = login_home + "/.nexus/server/builds/v2";
    const std::string nx_harness = login_home + "/.nexus/server/harness/claude/agy";
    for (const auto& d : {ai_home, tmp_dir, sdk, nx_builds, nx_harness, login_home + "/.ssh",
                          login_home + "/.config/nova-bus", login_home + "/Documents",
                          login_home + "/Music", login_home + "/.nexus/server/keys",
                          login_home + "/.nexus-vault-wrap"}) {
        fs::create_directories(d);
    }

    std::vector<std::string> candidate_paths = {
        "/",
        "/Users",
        login_home,
        login_home + "/workspaces",
        login_home + "/.ssh",
        login_home + "/.ssh/keys",
        login_home + "/.config/nova-bus",
        login_home + "/.nexus/server/keys",
        login_home + "/Documents",
        login_home + "/Music/Apple Music",
        login_home + "/.nexus-vault-wrap",
        login_home + "/.nexus-vault-wrap/0123.key",
        ai_home + "/../sibling",
        sdk,
        ai_home,
        tmp_dir,
        nx_builds,
        nx_harness,
        "/opt/evil:colon",
    };
    std::vector<std::string> dropped;
    std::vector<std::string> kept = wall_floor(candidate_paths, ai_home, login_home, {}, &dropped);
    CHECK(std::find(kept.begin(), kept.end(), sdk) != kept.end());
    CHECK(std::find(kept.begin(), kept.end(), ai_home) != kept.end());
    CHECK(std::find(kept.begin(), kept.end(), tmp_dir) != kept.end());
    CHECK(std::find(kept.begin(), kept.end(), nx_builds) != kept.end());
    CHECK(std::find(kept.begin(), kept.end(), nx_harness) != kept.end());
    CHECK(std::find(kept.begin(), kept.end(), "/") == kept.end());
    CHECK(std::find(kept.begin(), kept.end(), login_home) == kept.end());
    CHECK(std::find(kept.begin(), kept.end(), login_home + "/.ssh") == kept.end());
    CHECK(std::find(kept.begin(), kept.end(), login_home + "/.nexus/server/keys") == kept.end());
    CHECK(std::find(kept.begin(), kept.end(), login_home + "/Documents") == kept.end());
    CHECK(std::find(kept.begin(), kept.end(), login_home + "/.nexus-vault-wrap") == kept.end());
    CHECK(std::find(kept.begin(), kept.end(), login_home + "/.nexus-vault-wrap/0123.key") == kept.end());
    CHECK(dropped.size() == 14);

    // Every server's directory is as the first one's: its key's folder and its private places never, what an AI is given
    // there yes.
    for (const char* in : {"/.nexus-v2", "/.nexus-v2/vault", "/.nexus-v2/store/x", "/.nexus-v2/mcp/emma", "/.nexus-v2/ais/emma",
                           "/.nexus-v2-vault-wrap", "/.nexus-v2-vault-wrap/0123.key", "/.Nexus-V2/vault"}) {
        const bool kept_it = !wall_floor({login_home + in}, ai_home, login_home, {}, nullptr).empty();
        if (kept_it) std::fprintf(stderr, "own directories: the floor lets %s through\n", in);
        CHECK(!kept_it);
    }
    for (const char* in : {"/.nexus-v2/harness/claude/emma", "/.nexus-v2/work/emma", "/.nexus-v2/tmp/emma",
                           "/.nexus-v2/ais/emma/memory", "/.nexus-v2/builds/one", "/.nexus-v2/drivers/git-ways/emma.home",
                           "/.nexus-v2/push-guard/git-hooks"}) {
        CHECK(wall_floor({login_home + in}, ai_home, login_home, {}, nullptr).size() == 1);
    }

    // The push guard's hooks, which every walled git reads (app/engine/git_grant.h).
    for (const char* in : {"/.nexus/push-guard", "/.nexus/server/push-guard/git-hooks", "/.nexus/studio-recovery/push-guard"}) {
        CHECK(wall_floor({login_home + in}, ai_home, login_home, {}, nullptr).size() == 1);
    }
    for (const char* in : {"/.nexus/push-guard2", "/.nexus/studio-recovery", "/.nexus/studio-recovery/profile", "/.nexus/a/b/push-guard",
                           "/.nexus/vault/push-guard", "/.nexus/mcp/push-guard", "/.nexus/accounts/push-guard", "/.nexus/ais/push-guard"}) {
        CHECK(wall_floor({login_home + in}, ai_home, login_home, {}, nullptr).empty());
    }

    // The seats' MCP endpoints, ~/.nexus/mcp/<seat>/ep-*: the floor has no seat to narrow by, so an exception for the
    // directory would open every seat's endpoints to any grant. No place in it passes, this seat's own included, nor
    // the server's copy of it, in any case.
    for (const char* in : {"/.nexus/mcp", "/.nexus/mcp/emma", "/.nexus/mcp/emma/ep-1", "/.nexus/mcp/stella/ep-1",
                           "/.nexus/MCP/stella/ep-1", "/.nexus/server/mcp", "/.nexus/server/mcp/emma/ep-1",
                           "/.nexus/server/mcp/stella/ep-1"}) {
        std::vector<std::string> out;
        CHECK(wall_floor({login_home + in}, ai_home, login_home, {}, &out).empty());
        CHECK(out.size() == 1);
    }

    // Command pre-flight refusals.
    for (const char* bad : {
             "find / -name tla2tools.jar",
             "find ~",
             "ls -R /Users",
             "du -sh /Volumes",
             "stat /Library",
             "tree /System",
             "mdfind SecretFile",
             "cd / && pwd",
             "cd .. && ls",
             "ls /*",
             "cat ~/.ssh/id_ed25519",
             "cat $HOME/Music/song.m4a",
             "grep -r token /Users",
         }) {
        RefusalStatus st = check_command_line(bad, ai_home, ai_home, login_home, tmp_dir);
        CHECK_DETAIL(!st.ok && st.code == "root_walk_refused", std::string("expected refuse for: ") + bad);
    }

    // Direct exec argv root walk refusal.
    RefusalStatus bad_argv = check_exec_argv({"/usr/bin/find", "/", "-name", "foo"}, ai_home, ai_home, login_home, tmp_dir);
    CHECK(!bad_argv.ok && bad_argv.code == "root_walk_refused");

    // Safe commands inside ai_home & tmp_dir pass!
    for (const char* good : {
             "find . -name '*.cpp'",
             "ls -la",
             "command -v clang++",
             "grep -e /Users notes.txt",
             "cat <<EOF\nfind / inside heredoc is text\nEOF\necho done",
         }) {
        RefusalStatus st = check_command_line(good, ai_home, ai_home, login_home, tmp_dir);
        CHECK_DETAIL(st.ok, std::string("unexpected refuse: ") + good + " -> " + st.message);
    }
}

void test_darwin_ioctl_is_limited_to_null(const std::string& base) {
    const std::string login_home = base + "/ioctl-home";
    const std::string ai_home = login_home + "/seat";
    const std::string tmp_dir = base + "/ioctl-tmp";
    fs::create_directories(ai_home);
    fs::create_directories(tmp_dir);

    HostCapabilities mac;
    mac.os = TargetOS::macos;
    mac.arch = CpuArch::arm64;
    mac.sandbox_exec_available = true;

    WallPolicySpec spec;
    spec.role = SeatRole::ai;
    spec.login_home = login_home;
    spec.ai_home = ai_home;
    spec.tmp_dir = tmp_dir;
    spec.cwd = ai_home;
    spec.net_deny = true;
    spec.preflight_command = false;
    spec.argv = {"/bin/sh"};

    const WallPlan plan = build_plan(spec, mac);
    CHECK(plan.ok());
    const std::string& profile = plan.darwin.profile_text;
    const std::string grant = "(allow file-ioctl (literal \"/dev/null\"))\n";
    const auto at = profile.find(grant);
    CHECK(at != std::string::npos);
    if (at != std::string::npos) {
        // This is the only ioctl rule. Other device paths and writable directories get no ioctl grant.
        CHECK(profile.find("file-ioctl") == at + std::string("(allow ").size());
        CHECK(profile.find("file-ioctl", at + grant.size()) == std::string::npos);
    }
    CHECK(profile.find("(allow file-write* (literal \"/dev/null\") (literal \"/dev/tty\"))\n") != std::string::npos);
}

void test_secret_guard_and_policy_refusals(const std::string& base) {
    std::printf("-- EnvArgvGuard, Vault trait, admin vs non-admin, ssh/egress/push-guard policy\n");
    const std::string login_home = base + "/p_alice";
    const std::string ai_home = login_home + "/emma";
    const std::string sib_home = login_home + "/rowan";
    const std::string tmp_dir = base + "/p_tmp";
    const std::string standin_dir = base + "/p_standins";
    const std::string sdk = base + "/p_sdk";
    for (const auto& d : {ai_home, sib_home, tmp_dir, standin_dir, sdk}) fs::create_directories(d);
    write_file_str(sdk + "/runme", "#!/bin/sh\necho hi\n", 0700);
    CHECK(write_ssh_stand_ins(standin_dir).ok);

    HostCapabilities fake_mac;
    fake_mac.os = TargetOS::macos;
    fake_mac.arch = CpuArch::arm64;
    fake_mac.sandbox_exec_available = true;

    HostCapabilities fake_linux;
    fake_linux.os = TargetOS::linux_os;
    fake_linux.arch = CpuArch::x86_64;
    fake_linux.landlock_available = true;
    fake_linux.landlock_abi = 8;
    fake_linux.seccomp_available = true;

    // 1) EnvArgvGuard never leaks raw secrets in findings or plan refusals.
    {
        LiteralSecretDetector vault({"super-secret-vault-value-999"});
        const std::string sk = "sk-ant-api03-very-sensitive-token-abcde";
        const std::string pem = "-----BEGIN OPENSSH PRIVATE KEY-----\nabcdef";
        WallPolicySpec s;
        s.role = SeatRole::ai;
        s.login_home = login_home;
        s.ai_home = ai_home;
        s.tmp_dir = tmp_dir;
        s.cwd = ai_home;
        s.extra_read_dirs = {sdk};
        s.explicit_env = {"SECRET_A=" + sk, "VAULT_VAL=prefix-super-secret-vault-value-999-suffix"};
        s.argv = {sdk + "/runme", pem};
        WallPlan p = build_plan(s, fake_linux, vault);
        CHECK(!p.ok() && contains_code(p.refusals, "secret_in_env_or_argv"));
        CHECK(!any_detail_contains(p.refusals, sk));
        CHECK(!any_detail_contains(p.refusals, "super-secret-vault-value-999"));
        CHECK(!any_detail_contains(p.refusals, "abcdef"));
    }

    // 1b) An ordinary name is no key, and a key is found wherever a word starts.
    {
        const auto refused = [&](const std::string& argument) {
            WallPolicySpec s;
            s.role = SeatRole::ai;
            s.login_home = login_home;
            s.ai_home = ai_home;
            s.tmp_dir = tmp_dir;
            s.cwd = ai_home;
            s.extra_read_dirs = {sdk};
            s.argv = {sdk + "/runme", argument};
            const WallPlan p = build_plan(s, fake_linux);
            CHECK(p.ok() != contains_code(p.refusals, "secret_in_env_or_argv"));
            return !p.ok();
        };
        const std::string tail = "fictional0key1of2no3account";
        const std::string harmless = "disk-nova-space-timer-fix";
        for (const std::string& name : {harmless, "--branch=rowan/" + harmless, std::string("task-proj-notes-for-the-next-release"),
                                        std::string("risk-ant-hill"), "x_sk-" + tail, "xAIza" + tail, std::string("sk-short")}) {
            CHECK_DETAIL(!refused(name), name);
        }
        for (const std::string lead : {"sk-", "sk-ant-", "sk-proj-", "AIza", "AGE-SECRET-KEY-PQ-1", "NXKEY-SECRET-V2-"}) {
            for (const std::string before : {"", " ", "=", ":", "\"", "'", "/"}) {
                CHECK_DETAIL(refused("a" + before + lead + tail) == (!before.empty() || lead.size() > 10), before + lead);
                CHECK_DETAIL(refused(before + lead + tail), before + lead);
            }
            CHECK_DETAIL(refused(harmless + " " + lead + tail), lead);
            CHECK_DETAIL(refused(lead.substr(0, 3) + " x" + lead + " " + lead + tail), lead);
        }
    }

    // 2) Admin unwalled allowed ONLY for SeatRole::admin with explicit audit warning; refused for ai & child!
    {
        WallPolicySpec s_admin;
        s_admin.role = SeatRole::admin;
        s_admin.admin_unwalled = true;
        s_admin.seat_name = "admin-emma";
        s_admin.login_home = login_home;
        s_admin.ai_home = ai_home;
        s_admin.tmp_dir = tmp_dir;
        s_admin.cwd = ai_home;
        s_admin.argv = {sdk + "/runme"};
        WallPlan p_admin = build_plan(s_admin, fake_mac);
        CHECK(p_admin.ok() && p_admin.unwalled);
        CHECK(!p_admin.warnings.empty() && p_admin.warnings[0].find("admin seat") != std::string::npos);

        WallPolicySpec s_ai = s_admin;
        s_ai.role = SeatRole::ai;
        WallPlan p_ai = build_plan(s_ai, fake_mac);
        CHECK(!p_ai.ok() && contains_code(p_ai.refusals, "non_admin_unwalled"));

        s_ai.role = SeatRole::child;
        WallPlan p_ch = build_plan(s_ai, fake_linux);
        CHECK(!p_ch.ok() && contains_code(p_ch.refusals, "non_admin_unwalled"));
    }

    // 3) SSH stripping, --env SSH_AUTH_SOCK refusal, port 22 refusal, non-loopback refusal, sibling isolation, child outer containment.
    {
        WallPolicySpec s;
        s.role = SeatRole::ai;
        s.login_home = login_home;
        s.ai_home = ai_home;
        s.tmp_dir = tmp_dir;
        s.cwd = ai_home;
        s.ssh_stand_in_dir = standin_dir;
        s.sibling_homes = {sib_home};
        s.extra_read_dirs = {sdk};
        s.caller_env = {"PATH=/usr/bin:/bin", "SSH_AUTH_SOCK=/tmp/agent.sock", "SSH_AGENT_PID=123",
                        "GIT_ASKPASS=/bin/echo", "SSH_ASKPASS=/bin/echo", "NOVA_RESERVE_CPUS=4", "BAD_VAR=dropme"};
        s.argv = {sdk + "/runme"};
        WallPlan p_mac = build_plan(s, fake_mac);
        CHECK(p_mac.ok());
        CHECK(p_mac.darwin.profile_text.find("(deny default (with no-report))") != std::string::npos);
        CHECK(p_mac.darwin.profile_text.find("(deny network-outbound (remote ip \"*:22\"))") != std::string::npos);
        CHECK(p_mac.darwin.profile_text.find("/usr/bin/ssh") != std::string::npos);
        CHECK(p_mac.darwin.profile_text.find("ID_[^/.]*$") != std::string::npos);
        CHECK(p_mac.darwin.profile_text.find("(allow file-read* (subpath \"/\"))") == std::string::npos);
        CHECK(p_mac.darwin.profile_text.find("(allow file-read* (subpath \"/Users\"))") == std::string::npos);

        // Verify env stripped SSH vars & prepended stand-ins FIRST on PATH & kept NOVA_RESERVE_CPUS=4.
        bool has_standin_path = false, has_reserve = false, has_ssh_sock = false, has_bad = false;
        for (const auto& e : p_mac.env) {
            if (e.rfind("PATH=" + fs::weakly_canonical(standin_dir).generic_string() + ":", 0) == 0)
                has_standin_path = true;
            if (e == "NOVA_RESERVE_CPUS=4") has_reserve = true;
            if (e.rfind("SSH_AUTH_SOCK=", 0) == 0 || e.rfind("GIT_ASKPASS=", 0) == 0 ||
                e.rfind("SSH_AGENT_PID=", 0) == 0 || e.rfind("SSH_ASKPASS=", 0) == 0)
                has_ssh_sock = true;
            if (e.rfind("BAD_VAR=", 0) == 0) has_bad = true;
        }
        CHECK(has_standin_path && has_reserve && !has_ssh_sock && !has_bad);

        // Explicit pass_env SSH_AUTH_SOCK & port 22 & remote net_allow refused.
        WallPolicySpec bad = s;
        bad.pass_env = {"SSH_AUTH_SOCK"};
        bad.net_allow = {"127.0.0.1:22", "8.8.8.8:443"};
        bad.extra_read_dirs.push_back(sib_home);
        WallPlan p_bad = build_plan(bad, fake_linux);
        CHECK(!p_bad.ok());
        CHECK(contains_code(p_bad.refusals, "ssh_env_refused"));
        CHECK(contains_code(p_bad.refusals, "bad_net"));
        CHECK(contains_code(p_bad.refusals, "wall_floor_read"));
        CHECK(p_bad.linux_plan.seccomp_program.size() > 10);

        // The vault's resolved wrap directory (spec.protected_dirs) is refused by the plan itself, and so is any
        // directory holding it, even with no engine check in front (t-sp-later-vault).
        {
            const std::string wrap_parent = base + "/p_keys";
            const std::string wrap_dir = wrap_parent + "/vault-wrap";
            fs::create_directories(wrap_dir);
            WallPolicySpec w = s;
            w.extra_read_dirs = {sdk, wrap_parent};
            CHECK(!contains_code(build_plan(w, fake_linux).refusals, "wall_floor_read"));
            w.protected_dirs = {wrap_dir};
            for (const std::string& grant : {wrap_parent, wrap_dir, wrap_dir + "/in"}) {
                if (grant == wrap_dir + "/in") fs::create_directories(grant);
                w.extra_read_dirs = {sdk, grant};
                CHECK(contains_code(build_plan(w, fake_linux).refusals, "wall_floor_read"));
                w.extra_read_dirs = {sdk};
                w.extra_write_dirs = {grant};
                CHECK(contains_code(build_plan(w, fake_linux).refusals, "wall_floor_write"));
                w.extra_write_dirs.clear();
            }
            w.extra_read_dirs = {sdk};
            CHECK(!contains_code(build_plan(w, fake_linux).refusals, "wall_floor_read"));
        }

        // Child wall cannot widen outside parent's outer_write_dirs/outer_read_dirs.
        WallPolicySpec ch;
        ch.role = SeatRole::child;
        ch.login_home = login_home;
        ch.ai_home = ai_home;
        ch.tmp_dir = tmp_dir;
        ch.cwd = ai_home;
        ch.outer_write_dirs = {ai_home + "/sub_only"};
        ch.outer_read_dirs = {ai_home + "/sub_only"};
        ch.extra_read_dirs = {sdk};
        ch.argv = {sdk + "/runme"};
        WallPlan p_child = build_plan(ch, fake_linux);
        CHECK(!p_child.ok() && contains_code(p_child.refusals, "outside_outer_wall"));
    }

    // 4) Push guard wiring & tamper check.
    {
        const std::string pg_dir = base + "/push_guard";
        fs::create_directories(pg_dir + "/git-hooks");
        write_file_str(pg_dir + "/git-hooks/pre-push", "#!/bin/sh\nexit 0\n", 0700);
#if !defined(_WIN32)
        ::chmod((pg_dir + "/git-hooks").c_str(), 0700);
        ::chmod(pg_dir.c_str(), 0700);
#endif
        std::vector<std::string> env = {"GIT_CONFIG_COUNT=1", "GIT_CONFIG_KEY_0=url.https://x.insteadOf",
                                        "GIT_CONFIG_VALUE_0=git@x"};
        std::vector<std::string> rds;
        std::string notice;
        RefusalStatus ok_pg = wire_push_guard(pg_dir, env, rds, notice, true);
        CHECK(ok_pg.ok && notice.empty());
        CHECK(!rds.empty());
        CHECK(std::find(env.begin(), env.end(), "GIT_CONFIG_COUNT=2") != env.end());
        CHECK(std::find(env.begin(), env.end(), "GIT_CONFIG_KEY_1=core.hooksPath") != env.end());

#if !defined(_WIN32)
        // Group-writable push guard refused!
        ::chmod(pg_dir.c_str(), 0770);
        std::vector<std::string> env2;
        std::vector<std::string> rds2;
        RefusalStatus bad_pg = wire_push_guard(pg_dir, env2, rds2, notice, true);
        CHECK(!bad_pg.ok && bad_pg.code == "push_guard_tamper");
        ::chmod(pg_dir.c_str(), 0700);
#endif
    }

    // 5) Missing Landlock / Seccomp / ABI < 4 without net_deny checks.
    {
        HostCapabilities no_ll = fake_linux;
        no_ll.landlock_available = false;
        no_ll.landlock_abi = 0;
        WallPolicySpec s;
        s.role = SeatRole::ai;
        s.login_home = login_home;
        s.ai_home = ai_home;
        s.tmp_dir = tmp_dir;
        s.cwd = ai_home;
        s.extra_read_dirs = {sdk};
        s.argv = {sdk + "/runme"};
        CHECK(contains_code(build_plan(s, no_ll).refusals, "no_sandbox"));

        HostCapabilities abi2 = fake_linux;
        abi2.landlock_abi = 2;
        // Below ABI 6 nothing keeps the seat's signals inside the wall: refused, as v1 (abi_too_old); at 6 it plans.
        CHECK(contains_code(build_plan(s, abi2).refusals, "abi_too_old"));
        HostCapabilities abi5 = fake_linux;
        abi5.landlock_abi = 5;
        CHECK(contains_code(build_plan(s, abi5).refusals, "abi_too_old"));
        abi5.landlock_abi = 6;
        CHECK(build_plan(s, abi5).ok());
        s.net_deny = false;
        CHECK(contains_code(build_plan(s, abi2).refusals, "ssh_unenforceable"));
    }
}

// PR #1270 review (walled drivers had no network): net_egress_tcp, v1's --net-tcp, and deny_write, v1's
// --deny-write (macOS only; the Linux wall refuses it), in the planner, on fake Linux and macOS hosts (no kernel, no sockets).
void test_egress_ports_and_deny_write_plans(const std::string& base) {
    std::printf("-- egress ports (--net-tcp) and deny_write (--deny-write, macOS) in the planner\n");
    const std::string login_home = base + "/eg_alice";
    const std::string ai_home = login_home + "/emma";
    const std::string tmp_dir = base + "/eg_tmp";
    for (const auto& d : {ai_home + "/src", ai_home + "/keep/inner", ai_home + "/deep/a/b", ai_home + "/deep/c",
                          tmp_dir}) {
        fs::create_directories(d);
    }
    write_file_str(ai_home + "/notes.txt", "n");
    const std::string ai = real_if_exists_for_test(ai_home);  // rules name canonical paths

    HostCapabilities lin;
    lin.os = TargetOS::linux_os;
    lin.arch = CpuArch::x86_64;
    lin.landlock_available = true;
    lin.landlock_abi = 6;
    lin.seccomp_available = true;
    HostCapabilities mac;
    mac.os = TargetOS::macos;
    mac.arch = CpuArch::arm64;
    mac.sandbox_exec_available = true;

    auto spec = [&]() {
        WallPolicySpec s;
        s.role = SeatRole::ai;
        s.login_home = login_home;
        s.ai_home = ai_home;
        s.tmp_dir = tmp_dir;
        s.cwd = ai_home;
        s.net_deny = true;
        s.preflight_command = false;
        s.argv = {"/bin/sh"};
        return s;
    };
    auto rule_for = [](const WallPlan& p, const std::string& path) -> const LandlockRule* {
        for (const LandlockRule& r : p.linux_plan.rules) {
            if (r.path == path) return &r;
        }
        return nullptr;
    };
    auto has_desc = [](const WallPlan& p, const std::string& needle) {
        for (const std::string& d : p.linux_plan.seccomp_descriptions) {
            if (d.find(needle) != std::string::npos) return true;
        }
        return false;
    };

    // Linux cannot carve a deny out of an implicit system read grant. Use the planner only.
    {
        WallPolicySpec s = spec();
        for (const char* denied : {"/usr", "/usr/nexus-wall-plan-fixture", "/run/systemd/resolve/nexus-wall-plan-fixture"}) {
            s.deny_dirs = {denied};
            const WallPlan p = build_plan(s, lin);
            CHECK(!p.ok());
            CHECK(contains_code(p.refusals, "deny_inside"));
        }
        s.deny_dirs = {"/usr-nexus-wall-plan-fixture"};
        const WallPlan sibling = build_plan(s, lin);
        CHECK(sibling.ok());
        CHECK(rule_for(sibling, "/usr") != nullptr);

        s.deny_dirs = {"/usr/nexus-wall-plan-fixture"};
        CHECK(build_plan(s, mac).ok());
    }

    // A resolver outside the fixed system roots also has an implicit Linux read grant.
    {
        HostCapabilities resolver_host = lin;
        const std::string resolver_parent = "/run/nexus-wall-resolver-fixture";
        const std::string resolver = resolver_parent + "/resolve";
        resolver_host.resolver_dir = resolver;
        for (const std::string& denied : {resolver_parent, resolver, resolver + "/private"}) {
            for (const bool inner : {false, true}) {
                WallPolicySpec s = spec();
                (inner ? s.inner_deny_dirs : s.deny_dirs) = {denied};
                const WallPlan p = build_plan(s, resolver_host);
                CHECK(!p.ok());
                CHECK(contains_code(p.refusals, "deny_inside"));
                CHECK(build_plan(s, lin).ok());
            }
        }

        WallPolicySpec s = spec();
        s.deny_dirs = {resolver + "-sibling"};
        const WallPlan p = build_plan(s, resolver_host);
        CHECK(p.ok());
        const auto* rule = rule_for(p, resolver);
        const auto* system_rule = rule_for(p, "/usr");
        CHECK(rule != nullptr && system_rule != nullptr && rule->access == system_rule->access);
    }

    // The planner validates descriptor numbers without opening them.
    {
        WallPolicySpec s = spec();
        s.preserve_fds = {43, 3, 43, 18};
        s.dial_fds = {35, 18, 35};
        const WallPlan p = build_plan(s, lin);
        CHECK(p.ok());
        CHECK((p.linux_plan.keep_fds == std::vector<int>{3, 18, 35, 43}));
    }
    for (const int invalid_fd : {-1, 0, 1, 2}) {
        WallPolicySpec s = spec();
        s.preserve_fds = {18, invalid_fd};
        CHECK(contains_code(build_plan(s, lin).refusals, "bad_preserve_fd"));
        CHECK(contains_code(build_plan(s, mac).refusals, "bad_preserve_fd"));
    }

    // 1) Linux: port 443 to any host, Landlock connect rule, seccomp admits TCP streams and UDP datagrams (DNS).
    {
        WallPolicySpec s = spec();
        s.net_egress_tcp = {443};
        const WallPlan p = build_plan(s, lin);
        CHECK(p.ok());
        CHECK(p.net_egress_ports.size() == 1 && p.net_egress_ports[0] == 443);
        CHECK(p.linux_plan.handled_net != 0);
        CHECK(std::find(p.linux_plan.connect_ports.begin(), p.linux_plan.connect_ports.end(), 443) !=
              p.linux_plan.connect_ports.end());
        CHECK(p.linux_plan.connect_ports.size() == 1);  // 443 and nothing else
        CHECK(has_desc(p, "TCP streams and UDP datagrams"));
        CHECK(!has_desc(p, "all non-AF_NETLINK inet/packet sockets"));
        CHECK(p.wall_line.find("egress=tcp:443") != std::string::npos);
    }
    // 2) The finding's state: net_deny with no ports is closed (no inet socket at all).
    {
        const WallPlan p = build_plan(spec(), lin);
        CHECK(p.ok() && p.linux_plan.connect_ports.empty());
        CHECK(has_desc(p, "all non-AF_NETLINK inet/packet sockets"));
    }
    // 3) Refusals: egress without net_deny, port 22 under no_ssh, port 0, Landlock ABI < 4.
    {
        WallPolicySpec s = spec();
        s.net_egress_tcp = {443};
        s.net_deny = false;
        CHECK(contains_code(build_plan(s, lin).refusals, "bad_net"));
        s = spec();
        s.net_egress_tcp = {22};
        CHECK(contains_code(build_plan(s, lin).refusals, "bad_net"));
        s.net_egress_tcp = {0};
        CHECK(contains_code(build_plan(s, lin).refusals, "bad_net"));
        s.net_egress_tcp = {443};
        HostCapabilities old_kernel = lin;
        old_kernel.landlock_abi = 3;
        CHECK(contains_code(build_plan(s, old_kernel).refusals, "net_unenforceable"));
    }
    // 4) macOS: any-host TCP 443 and the system resolver.
    {
        WallPolicySpec s = spec();
        s.net_egress_tcp = {443};
        const WallPlan p = build_plan(s, mac);
        CHECK(p.ok());
        CHECK(p.darwin.profile_text.find("(allow network-outbound (remote tcp \"*:443\"))") != std::string::npos);
        CHECK(p.darwin.profile_text.find("/private/var/run/mDNSResponder") != std::string::npos);
        CHECK(p.darwin.profile_text.find("(remote tcp \"*:80\")") == std::string::npos);
        const WallPlan closed = build_plan(spec(), mac);
        CHECK(closed.ok() && closed.darwin.profile_text.find("(remote tcp \"*:") == std::string::npos);
    }
    // 4b) A listener of the program's own (net_listen_tcp, v1's --net-tcp ephemeral): the named port alone on both, and
    //     for port 0 the system's range to connect to. Without it no plan binds, listens or accepts.
    {
        HostCapabilities ranged = lin;
        ranged.ephemeral_low = 40000;
        ranged.ephemeral_high = 40002;
        WallPolicySpec s = spec();
        s.net_egress_tcp = {443, 40001};
        s.net_listen_tcp = {1455};
        const WallPlan one = build_plan(s, ranged);
        CHECK(one.ok() && one.linux_plan.bind_ports == std::vector<std::uint16_t>{1455});
        CHECK(one.linux_plan.connect_ports == (std::vector<std::uint16_t>{443, 40001}));
        CHECK(has_desc(one, "eperm: MSG_FASTOPEN") && !has_desc(one, "listen, accept"));
        CHECK(one.wall_line.find("listen=tcp:1455") != std::string::npos);
        s.net_listen_tcp = {0};
        const WallPlan any = build_plan(s, ranged);
        CHECK(any.ok() && any.linux_plan.bind_ports == std::vector<std::uint16_t>{0});
        CHECK(any.linux_plan.connect_ports == (std::vector<std::uint16_t>{443, 40001, 40000, 40002}));
        CHECK(contains_code(build_plan(s, lin).refusals, "net_unenforceable"));  // the range was not read
        for (const WallPlan* p : {&one, &any}) {
            std::string enc;
            LinuxWallPlan back;
            CHECK(serialize_linux_plan(p->linux_plan, enc) && deserialize_linux_plan(enc, back));
            CHECK(back.bind_ports == p->linux_plan.bind_ports && back.connect_ports == p->linux_plan.connect_ports);
            const std::string line = "L\t" + std::to_string(p->linux_plan.bind_ports[0]) + "\n";
            std::string cut = enc;
            cut.erase(cut.find(line), line.size());
            CHECK(!deserialize_linux_plan(cut, back));   // a listener lost on the way is no plan
        }
        const WallPlan mac_any = build_plan(s, mac);
        CHECK(mac_any.ok() && mac_any.darwin.profile_text.find(
                                  "(allow network-bind network-inbound (local tcp \"localhost:*\"))") != std::string::npos);
        CHECK(mac_any.darwin.profile_text.find("(allow network-outbound (remote tcp \"localhost:*\"))") != std::string::npos);
        s.net_listen_tcp = {1455};
        const std::string profile = build_plan(s, mac).darwin.profile_text;
        CHECK(profile.find("(local tcp \"localhost:1455\")") != std::string::npos &&
              profile.find("localhost:*") == std::string::npos);
        // No outbound port named: refused, unless the network is open and the listener is wanted all the same.
        WallPolicySpec open = s;
        open.net_egress_tcp.clear();
        open.net_listen_tcp = {0};
        CHECK(contains_code(build_plan(open, mac).refusals, "bad_net"));
        open.net_deny = false;
        open.listen_without_egress = true;
        CHECK(build_plan(open, mac).ok() && build_plan(open, ranged).ok());
        CHECK(build_plan(open, mac).darwin.profile_text.find(
                  "(allow network-bind network-inbound (local tcp \"localhost:*\"))") != std::string::npos);
        s.net_listen_tcp.clear();
        CHECK(has_desc(build_plan(s, ranged), "listen, accept, accept4"));
        CHECK(build_plan(s, mac).darwin.profile_text.find("network-bind") == std::string::npos);
        s.net_listen_tcp = {22};
        CHECK(contains_code(build_plan(s, lin).refusals, "bad_net"));
        s = spec();
        s.net_listen_tcp = {0};
        CHECK(contains_code(build_plan(s, ranged).refusals, "bad_net"));  // never without the egress it is for
        // The terminal it runs under, macOS alone, and nothing but a terminal.
        s = spec();
        s.terminal = "/dev/ttys012";
        {
            // Closed to every seat, and the program's own given back after: Seatbelt takes the last rule that matches.
            const std::string text = build_plan(s, mac).darwin.profile_text;
            const std::size_t closed = text.find("(deny file-read-data (regex #\"^/dev/(ttys|pty)[0-9a-z]+$\"))");
            const std::size_t own = text.find("(literal \"/dev/ttys012\")");
            CHECK(closed != std::string::npos && own != std::string::npos && own > closed);
            CHECK(closed > text.find("(subpath \"/dev\")"));
            CHECK(build_plan(spec(), mac).darwin.profile_text.find("(deny file-read-data (regex") != std::string::npos);
        }
        s.terminal = "/dev/disk0";
        CHECK(contains_code(build_plan(s, mac).refusals, "bad_terminal"));
    }
    // 5) deny_write on Linux is refused (PR #1270, third read): the split grant it needed put entry names the AI
    //    chose into the plan. The reviewer's own repro, names "z\nEND" and "y\nP\t5432" in the grant, now fails to
    //    plan; without deny_write the planner never reads the directory, and the plan carries no such name.
    {
        write_file_str(ai_home + "/z\nEND", "x");
        write_file_str(ai_home + "/y\nP\t5432", "x");
        WallPolicySpec s = spec();
        s.net_egress_tcp = {443};
        s.deny_write = {ai_home + "/keep"};
        const WallPlan p = build_plan(s, lin);
        CHECK(!p.ok() && contains_code(p.refusals, "deny_write_unsupported"));
        s.deny_write = {ai_home};
        CHECK(contains_code(build_plan(s, lin).refusals, "deny_write_unsupported"));
        s.deny_write.clear();
        const WallPlan q = build_plan(s, lin);
        CHECK(q.ok());
        std::string enc;
        CHECK(serialize_linux_plan(q.linux_plan, enc));
        CHECK(enc.find("END\n") == enc.size() - 4);  // one END, the trailer
        LinuxWallPlan back;
        CHECK(deserialize_linux_plan(enc, back));
        CHECK(back.connect_ports.size() == 1 && back.connect_ports[0] == 443);
        CHECK(back.seccomp_program.size() == q.linux_plan.seccomp_program.size() && !back.seccomp_program.empty());
        CHECK(rule_for(q, ai + "/src") == nullptr);  // the grant is one rule, its entries are never listed
        fs::remove(ai_home + "/z\nEND");
        fs::remove(ai_home + "/y\nP\t5432");
    }
    // 7) macOS: deny_write is a deny file-write* after the write allows; relative paths are refused.
    {
        WallPolicySpec s = spec();
        s.deny_write = {ai_home + "/keep"};
        const WallPlan p = build_plan(s, mac);
        CHECK(p.ok());
        const std::size_t allow_at = p.darwin.profile_text.find("(allow file-read* file-write* (subpath (param \"WRITE0\")))");
        const std::size_t deny_at = p.darwin.profile_text.find("(deny file-write* (subpath (param \"NOWRITE0\")))");
        CHECK(allow_at != std::string::npos && deny_at != std::string::npos && deny_at > allow_at);
        bool param = false;
        for (const std::string& kv : p.darwin.params) param = param || kv.rfind("NOWRITE0=", 0) == 0;
        CHECK(param);
        s.deny_write = {"relative/keep"};
        CHECK(contains_code(build_plan(s, mac).refusals, "bad_deny_write"));
    }
    // 8) A place kept out inside the home, and a path kept in its place: macOS denies the place after the write allow and
    //    pins the directories on the way to it; Linux, which can not, refuses to start, as it does a plain deny there.
    {
        WallPolicySpec s = spec();
        s.inner_deny_dirs = {ai_home + "/a/b/kept"};
        const WallPlan p = build_plan(s, mac);
        CHECK(p.ok());
        const std::string& text = p.darwin.profile_text;
        const std::size_t allow_at = text.find("(allow file-read* file-write* (subpath (param \"WRITE0\")))");
        const auto param_of = [&](const std::string& value) -> std::string {
            for (const std::string& kv : p.darwin.params)
                if (kv.size() > value.size() + 1 && kv.compare(kv.size() - value.size() - 1, std::string::npos, "=" + value) == 0)
                    return kv.substr(0, kv.find('='));
            return {};
        };
        const std::string kept = param_of(ai_home + "/a/b/kept");
        const std::size_t deny_at = text.find("(subpath (param \"" + kept + "\"))");
        CHECK(!kept.empty() && allow_at != std::string::npos && deny_at != std::string::npos && deny_at > allow_at);
        for (const char* up : {"/a", "/a/b"}) {
            const std::string pin = param_of(ai_home + up);
            CHECK(pin.rfind("PIN", 0) == 0);
            CHECK(text.find("(deny file-write-unlink (literal (param \"" + pin + "\")))") != std::string::npos);
        }
        CHECK(param_of(ai_home).rfind("PIN", 0) != 0);
        CHECK(contains_code(build_plan(s, lin).refusals, "deny_inside"));
        WallPolicySpec d = spec();
        d.deny_dirs = {ai_home + "/a/b/kept"};  // any other deny inside a grant is still a mistake
        CHECK(contains_code(build_plan(d, mac).refusals, "deny_inside"));
        WallPolicySpec k = spec();
        k.keep_in_place = {ai_home + "/.git"};
        CHECK(build_plan(k, mac).ok());
        CHECK(contains_code(build_plan(k, lin).refusals, "keep_in_place_unsupported"));
    }
    // Executable mappings follow the workspace grant and its explicit exclusion.
    {
        WallPolicySpec s = spec();
        const auto kept_out_path = real_if_exists_for_test(ai_home + "/keep");
        s.inner_deny_dirs = {kept_out_path};
        s.allow_unix_sockets = {ai + "/fixture.sock"};
        const WallPlan p = build_plan(s, mac);
        CHECK(p.ok());
        const auto param_for = [&](const char* prefix, const std::string& path) {
            for (const std::string& kv : p.darwin.params) {
                const auto equals = kv.find('=');
                if (kv.rfind(prefix, 0) == 0 && equals != std::string::npos && kv.substr(equals + 1) == path) {
                    return kv.substr(0, equals);
                }
            }
            return std::string{};
        };
        const auto project = param_for("WRITE", ai);
        const auto read = param_for("READ", ai);
        const auto kept_out = param_for("DENY", kept_out_path);
        const auto& text = p.darwin.profile_text;
        const auto allow = text.find("(allow file-map-executable (subpath (param \"" + project + "\")))");
        const auto allow_read = text.find("(allow file-map-executable (subpath (param \"" + read + "\")))");
        const auto deny = text.find("(deny file-map-executable (subpath (param \"" + kept_out + "\")))");
        CHECK(!project.empty() && !read.empty() && !kept_out.empty());
        CHECK(deny != std::string::npos && allow < deny && allow_read < deny);
        CHECK(text.find("(allow file-map-executable)") == std::string::npos);
        CHECK(text.find("(allow file-map-executable (subpath \"/\"))") == std::string::npos);
        CHECK(text.find("(allow file-map-executable (subpath \"/System/Library\"))") != std::string::npos);
        for (const auto* path : {"/dev", "/private/etc", "/private/var/db/timezone", "/private/var/select",
                                 "/Library/Preferences/com.apple.dt.Xcode.plist"}) {
            CHECK(text.find(std::string("(allow file-map-executable (subpath \"") + path + "\"))") == std::string::npos);
        }
        CHECK(text.find("(deny file-map-executable (regex #\"/ID_[^/.]*$\"))") != std::string::npos);
        CHECK(text.find("(allow process-exec file-read* (literal \"/usr/bin/nc\"))") != std::string::npos);
        CHECK(text.find("(allow file-map-executable (literal \"/usr/bin/nc\"))") == std::string::npos);
    }
}

// v1 891ecba74 (tests/policy/wall.cpp, models/MCProcessWall.tla): xcrun metal runs the Metal Toolchain, a cryptex
// cryptexd mounts under /private/var/run/com.apple.security.cryptexd/mnt, and Prax's shader step failed walled. The
// mount is read whole; /private/var/run and cryptexd's directory only by their own metadata, so sudo's and cryptexd's
// other directories (codex.system) stay unlisted.
void test_darwin_metal_toolchain_cryptex_reads(const std::string& base) {
    std::printf("-- macOS: the Metal Toolchain cryptex is a system root, its parents metadata only\n");
    const std::string login_home = base + "/mt_alice";
    const std::string ai_home = login_home + "/emma";
    const std::string tmp_dir = base + "/mt_tmp";
    fs::create_directories(ai_home);
    fs::create_directories(tmp_dir);
    HostCapabilities mac;
    mac.os = TargetOS::macos;
    mac.arch = CpuArch::arm64;
    mac.sandbox_exec_available = true;
    WallPolicySpec s;
    s.role = SeatRole::ai;
    s.login_home = login_home;
    s.ai_home = ai_home;
    s.tmp_dir = tmp_dir;
    s.cwd = ai_home;
    s.net_deny = true;
    s.preflight_command = false;
    s.argv = {"/bin/sh"};
    const WallPlan p = build_plan(s, mac);
    CHECK(p.ok());
    const std::string& t = p.darwin.profile_text;
    const std::string mnt = "/private/var/run/com.apple.security.cryptexd/mnt";
    const auto& roots = darwin_system_roots();
    CHECK(std::find(roots.begin(), roots.end(), mnt) != roots.end());
    const std::string grant = "(allow file-read* process-exec* (subpath \"" + mnt + "\"))";
    CHECK(t.find(grant) != std::string::npos);
    const std::string mapped = "(allow file-map-executable (subpath \"" + mnt + "\"))";
    CHECK(t.find(mapped) != std::string::npos);
    // The mount is named by those two alone (it is code, as every program root), and no place the wall lets be written is it, holds it or is in it. (A
    // place to write is a parameter of the profile, not in its text.)
    for (const std::string& kv : p.darwin.params) {
        const std::string at = kv.substr(kv.find('=') + 1) + "/";
        CHECK((mnt + "/").rfind(at, 0) != 0 && at.rfind(mnt + "/", 0) != 0);
    }
    std::size_t named = 0;
    for (std::size_t at = t.find(mnt); at != std::string::npos; at = t.find(mnt, at + 1)) ++named;
    CHECK(named == 2);
    CHECK(t.find("(literal \"/private/var/run\")") != std::string::npos);
    CHECK(t.find("(literal \"/private/var/run/com.apple.security.cryptexd\")") != std::string::npos);
    CHECK(t.find("(subpath \"/private/var/run\")") == std::string::npos);
    CHECK(t.find("(subpath \"/private/var/run/com.apple.security.cryptexd\")") == std::string::npos);
    CHECK(t.find("codex.system") == std::string::npos);
    CHECK(t.find("/private/var/run/sudo") == std::string::npos);
}

void test_live_kernel_wall_probes(const std::string& base) {
    const HostCapabilities host = probe_host_wall();
    std::printf("-- live kernel sandbox probes (%s)\n", host.note.c_str());
#if defined(__APPLE__)
    CHECK(host.sandbox_exec_available);
#elif defined(__linux__)
    CHECK(host.landlock_available && host.seccomp_available);
#endif

    const std::string self_exe = self_executable_path();
    CHECK(!self_exe.empty());
    const std::string exe_dir = fs::path(self_exe).parent_path().generic_string();

    const std::string login_home = base + "/live_alice";
    const std::string ai_home = login_home + "/ai_emma";
    const std::string sib_home = login_home + "/ai_rowan";
    const std::string tmp_dir = base + "/live_tmp";
    const std::string outside_dir = base + "/live_outside";
    const std::string standin_dir = base + "/live_standins";
    for (const auto& d : {ai_home, sib_home, tmp_dir, outside_dir, standin_dir, login_home + "/.ssh",
                          login_home + "/.nexus/server"}) {
        fs::create_directories(d);
    }
    CHECK(write_ssh_stand_ins(standin_dir).ok);
    write_file_str(sib_home + "/secret.txt", "SIBLING_SECRET");
    write_file_str(login_home + "/.ssh/id_ed25519", "FAKE_SSH_PRIVATE_KEY");
    write_file_str(login_home + "/.nexus/server/master.key", "FAKE_SERVER_KEY");
    write_file_str(ai_home + "/ID_TEST", "TEST_ID_KEY");
    write_file_str(ai_home + "/id_map.go", "package mapgo");

    // Bind a loopback TCP listener to verify net_allow vs blocked port & port 22!
    int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(listener >= 0);
    struct sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind_addr.sin_port = 0;
    CHECK(::bind(listener, reinterpret_cast<struct sockaddr*>(&bind_addr), sizeof(bind_addr)) == 0);
    CHECK(::listen(listener, 4) == 0);
    socklen_t len = sizeof(bind_addr);
    CHECK(::getsockname(listener, reinterpret_cast<struct sockaddr*>(&bind_addr), &len) == 0);
    const std::uint16_t allowed_port = ntohs(bind_addr.sin_port);
    const std::uint16_t blocked_port = (allowed_port == 45001) ? 45002 : 45001;

    auto base_spec = [&]() {
        WallPolicySpec s;
        s.role = SeatRole::ai;
        s.login_home = login_home;
        s.ai_home = ai_home;
        s.tmp_dir = tmp_dir;
        s.cwd = ai_home;
        s.sibling_homes = {sib_home};
        s.extra_read_dirs = {exe_dir};
        s.ssh_stand_in_dir = standin_dir;
        s.net_deny = true;
        s.net_allow = {"127.0.0.1:" + std::to_string(allowed_port)};
        s.no_ssh = true;
        s.caller_env = {"PATH=/usr/bin:/bin", "SSH_AUTH_SOCK=/tmp/evil.sock", "SSH_AGENT_PID=999",
                        "GIT_ASKPASS=/usr/bin/true", "SSH_ASKPASS=/usr/bin/true"};
#if defined(__linux__)
#if defined(__SANITIZE_ADDRESS__)
        s.explicit_env.push_back("ASAN_OPTIONS=detect_leaks=0");
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
        s.explicit_env.push_back("ASAN_OPTIONS=detect_leaks=0");
#endif
#endif
#endif
        return s;
    };

    // 1) Own ai_home and tmp_dir R+W succeeds.
    {
        WallPolicySpec s = base_spec();
        s.argv = {self_exe, "--probe", "rw", ai_home + "/own.txt", tmp_dir + "/tmp.txt"};
        RunResult r = run_walled(s);
        CHECK_DETAIL(r.launched && r.exit_code == 0 && r.stdout_text.find("RW_OK") != std::string::npos,
                     r.stderr_text);
    }

    // 2) Sibling AI home read DENIED by kernel (EACCES or EPERM).
    {
        WallPolicySpec s = base_spec();
        s.argv = {self_exe, "--probe", "try-read", sib_home + "/secret.txt"};
        RunResult r = run_walled(s);
        CHECK(r.launched && r.exit_code == 10 && r.stdout_text.find("READ_ERRNO=") != std::string::npos);
        CHECK(r.stdout_text.find("SIBLING_SECRET") == std::string::npos);
    }

    // 3) Outside write DENIED by kernel.
    {
        WallPolicySpec s = base_spec();
        s.argv = {self_exe, "--probe", "try-write", outside_dir + "/escape.txt"};
        RunResult r = run_walled(s);
        CHECK(r.launched && r.exit_code == 11 && r.stdout_text.find("WRITE_ERRNO=") != std::string::npos);
        CHECK(!fs::exists(outside_dir + "/escape.txt"));
    }

    // 3b) deny_write inside the AI's own home (v1's --deny-write). macOS, live: the denied directory stays readable
    //     and refuses writes; a sibling directory and the tmp dir stay writable. Linux: the wall refuses to start.
    {
        fs::create_directories(ai_home + "/nowrite");
        fs::create_directories(ai_home + "/yeswrite");
        write_file_str(ai_home + "/nowrite/readme.txt", "READ_ONLY_OK");
        WallPolicySpec s = base_spec();
        s.deny_write = {ai_home + "/nowrite"};
        s.argv = {self_exe, "--probe", "try-write", ai_home + "/nowrite/x.txt"};
        RunResult r = run_walled(s);
#if defined(__linux__)
        CHECK(!r.launched && contains_code(r.plan.refusals, "deny_write_unsupported"));
        CHECK(!fs::exists(ai_home + "/nowrite/x.txt"));
#else
        CHECK(r.launched && r.exit_code == 11);
        CHECK(!fs::exists(ai_home + "/nowrite/x.txt"));
        s.argv = {self_exe, "--probe", "try-read", ai_home + "/nowrite/readme.txt"};
        r = run_walled(s);
        CHECK(r.launched && r.exit_code == 0);
        s.argv = {self_exe, "--probe", "try-write", ai_home + "/yeswrite/y.txt"};
        r = run_walled(s);
        CHECK(r.launched && r.exit_code == 0);
        s.argv = {self_exe, "--probe", "try-write", tmp_dir + "/t.txt"};
        r = run_walled(s);
        CHECK(r.launched && r.exit_code == 0);
#endif
    }
#if defined(__APPLE__)
    // 3b') A place kept out inside the home, live: not read, not written, and its parents not moved from over it.
    {
        fs::create_directories(ai_home + "/way/kept");
        write_file_str(ai_home + "/way/kept/secret.txt", "KEPT_OUT");
        write_file_str(ai_home + "/way/open.txt", "OPEN");
        WallPolicySpec s = base_spec();
        s.inner_deny_dirs = {ai_home + "/way/kept"};
        for (const char* probe : {"try-read", "try-write"}) {
            s.argv = {self_exe, "--probe", probe, ai_home + "/way/kept/secret.txt"};
            const RunResult r = run_walled(s);
            CHECK(r.launched && r.exit_code != 0);
        }
        s.argv = {self_exe, "--probe", "try-read", ai_home + "/way/open.txt"};
        CHECK(run_walled(s).exit_code == 0);
        s.argv = {"/bin/mv", ai_home + "/way", ai_home + "/gone"};
        const RunResult r = run_walled(s);
        CHECK(r.launched && r.exit_code != 0);
        CHECK(fs::exists(ai_home + "/way/kept/secret.txt"));
    }
#endif

#if defined(__linux__)
    // 3c) The helper never grants through a symlink (PR #1270, third read). A plan whose rules name a symlink to
    //     outside_dir (last component) or a path through one (an earlier component) grants nothing there: an
    //     optional rule is skipped, a required one fails the wall. A plan that requires seccomp but has no program
    //     fails to apply before any of it is installed.
    {
        const std::string links = ai_home + "/links";
        fs::create_directories(links);
        fs::create_directories(outside_dir + "/via");
        std::error_code lec;
        fs::create_directory_symlink(outside_dir, links + "/out", lec);
        fs::create_directory_symlink(outside_dir, links + "/mid", lec);
        auto child = [&](const std::vector<LandlockRule>& extra, const std::string& target,
                         bool strip_seccomp = false) -> int {
            WallPlan p = build_plan(base_spec(), host);
            if (!p.ok()) return -1;
            for (const LandlockRule& r : extra) p.linux_plan.rules.push_back(r);
            if (strip_seccomp) p.linux_plan.seccomp_program.clear();  // a truncated plan: required, no program
            const pid_t pid = ::fork();
            if (pid == 0) {
                const int devnull = ::open("/dev/null", O_WRONLY);
                if (!detail::apply_kernel_wall_in_child(p, devnull)) ::_exit(20);
                const int fd = ::open(target.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
                if (fd < 0) ::_exit(11);
                ::close(fd);
                ::_exit(0);
            }
            int st = 0;
            while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {
            }
            return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
        };
        const std::uint64_t all_fs = build_plan(base_spec(), host).linux_plan.handled_fs;
        CHECK(child({{links + "/out", all_fs, false}}, links + "/out/escape1.txt") == 11);
        CHECK(!fs::exists(outside_dir + "/escape1.txt"));
        CHECK(child({{links + "/mid/via", all_fs, false}}, outside_dir + "/via/escape2.txt") == 11);
        CHECK(!fs::exists(outside_dir + "/via/escape2.txt"));
        CHECK(child({{links + "/out", all_fs, true}}, links + "/out/escape3.txt") == 20);
        CHECK(!fs::exists(outside_dir + "/escape3.txt"));
        CHECK(child({}, tmp_dir + "/never.txt", true) == 20);
        CHECK(!fs::exists(tmp_dir + "/never.txt"));
        CHECK(child({}, tmp_dir + "/ok.txt") == 0);  // the same plan with nothing added writes its own tmp dir
        fs::remove_all(links);
    }
#endif

#if defined(__APPLE__)
    // 3d) The Metal Toolchain's own metal runs walled where cryptexd has mounted one (v1 891ecba74,
    //     TestFunctionalMetalToolchainCryptexReads); /private/var/run is not listed.
    {
        const std::string mnt = "/private/var/run/com.apple.security.cryptexd/mnt";
        std::string metal;
        std::error_code mec;
        for (fs::directory_iterator it(mnt, mec), end; !mec && it != end; it.increment(mec)) {
            const std::string at = it->path().string() + "/Metal.xctoolchain/usr/bin/metal";
            std::error_code none;
            if (it->path().filename().string().rfind("com.apple.MobileAsset.MetalToolchain-", 0) == 0 &&
                fs::exists(at, none)) metal = at;
        }
        WallPolicySpec s = base_spec();
        if (metal.empty()) {
            std::printf("   no Metal Toolchain cryptex is found here: its metal was not run\n");
        } else {
            s.argv = {metal, "--version"};
            const RunResult r = run_walled(s);
            CHECK_DETAIL(r.launched && r.exit_code == 0 &&
                             (r.stdout_text + r.stderr_text).find("Apple metal") != std::string::npos,
                         r.stdout_text + r.stderr_text);
            std::printf("   the Metal Toolchain's metal ran walled\n");
        }
        s.argv = {"/bin/ls", "/private/var/run"};
        s.preflight_command = false;
        const RunResult listed = run_walled(s);
        CHECK_DETAIL(listed.launched && listed.exit_code != 0 &&
                         listed.stderr_text.find("Operation not permitted") != std::string::npos,
                     listed.stdout_text + listed.stderr_text);
    }
#endif

    // 4) ~/.ssh key and ~/.nexus/server DENIED both pre-flight and by kernel; macOS ID_* denied while id_map.go allowed!
    {
        WallPolicySpec s_pre = base_spec();
        s_pre.argv = {self_exe, "--probe", "try-read", login_home + "/.ssh/id_ed25519"};
        CHECK(!run_walled(s_pre).launched);

        WallPolicySpec s = base_spec();
        s.preflight_command = false;  // bypass argv path floor to test raw kernel Seatbelt/Landlock denial directly
        s.argv = {self_exe, "--probe", "try-read", login_home + "/.ssh/id_ed25519"};
        RunResult r1 = run_walled(s);
        CHECK(r1.launched && r1.exit_code == 10);

        s.argv = {self_exe, "--probe", "try-read", login_home + "/.nexus/server/master.key"};
        RunResult r2 = run_walled(s);
        CHECK(r2.launched && r2.exit_code == 10);

#if defined(__APPLE__)
        s.argv = {self_exe, "--probe", "try-read", ai_home + "/ID_TEST"};
        RunResult r_id = run_walled(s);
        CHECK(r_id.launched && r_id.exit_code == 10);

        s.argv = {self_exe, "--probe", "try-read", ai_home + "/id_map.go"};
        RunResult r_go = run_walled(s);
        CHECK(r_go.launched && r_go.exit_code == 0 && r_go.stdout_text.find("package mapgo") != std::string::npos);
#endif
    }

    // 5) SSH_AUTH_SOCK / askpass stripped in child env; stand-in `ssh` runs and guides to nexus_ssh with exit 255.
    {
        WallPolicySpec s = base_spec();
        s.argv = {self_exe, "--probe", "env-check"};
        RunResult r = run_walled(s);
        CHECK(r.launched && r.exit_code == 0);
        CHECK(r.stdout_text.find("SSH_AUTH_SOCK=UNSET") != std::string::npos);
        CHECK(r.stdout_text.find("SSH_AGENT_PID=UNSET") != std::string::npos);
        CHECK(r.stdout_text.find("GIT_ASKPASS=UNSET") != std::string::npos);
        CHECK(r.stdout_text.find("SSH_ASKPASS=UNSET") != std::string::npos);

        WallPolicySpec s_ssh = base_spec();
        s_ssh.argv = {"ssh", "vision", "hostname"};
        RunResult r_ssh = run_walled(s_ssh);
        CHECK(r_ssh.launched && r_ssh.exit_code == 255 &&
              r_ssh.stderr_text.find("nexus_ssh") != std::string::npos);

#if defined(__APPLE__)
        if (fs::exists("/usr/bin/ssh")) {
            WallPolicySpec s_raw = base_spec();
            s_raw.argv = {"/usr/bin/ssh", "-V"};
            RunResult r_raw = run_walled(s_raw);
            CHECK(r_raw.launched && r_raw.exit_code != 0);
        }
#endif
    }

#if defined(__APPLE__)
    // 5b) macOS lets a walled program read the arguments and environment of another process of its login: the kernel asks
    //     no sandbox about it (policy.cpp, at (allow sysctl-read)). So the wall promises nothing there, and what is shown
    //     is said, not judged: a macOS that refuses it is only better. What is checked is the guard we do have: a program
    //     with a secret in its arguments or its environment is not started.
    {
        const std::string pid = std::to_string(::getpid());
        WallPolicySpec s = base_spec();
        s.argv = {self_exe, "--probe", "read-procargs", pid};
        const RunResult r = run_walled(s);
        CHECK_DETAIL(r.launched && (r.exit_code == 0 || r.exit_code == 13), r.stdout_text + r.stderr_text);
        std::printf("   another process's arguments, read from inside the macOS wall: %s",
                    r.exit_code == 0 ? "yes (as known)\n" : "refused by this macOS\n");
        const std::string secret = "sk-ant-api03-very-sensitive-token-abcde";
        for (const bool in_env : {false, true}) {
            WallPolicySpec with = base_spec();
            with.argv = {self_exe, "--probe", "read-procargs", pid};
            if (in_env) with.explicit_env = {"MADE_UP=" + secret};
            else with.argv.push_back(secret);
            const WallPlan plan = build_plan(with, probe_host_wall());
            CHECK(!plan.ok() && contains_code(plan.refusals, "secret_in_env_or_argv"));
            CHECK(!any_detail_contains(plan.refusals, secret));
        }
    }
#endif

    // 6) Kernel egress checks: allowed loopback port succeeds; port 22, non-allowed port, UDP fail EPERM/EACCES!
    {
        WallPolicySpec s = base_spec();
        s.argv = {self_exe, "--probe", "tcp-connect", std::to_string(allowed_port)};
        RunResult r_ok = run_walled(s);
        CHECK_DETAIL(r_ok.launched && r_ok.exit_code == 0 &&
                         r_ok.stdout_text.find("CONNECT_OK") != std::string::npos,
                     r_ok.stdout_text + r_ok.stderr_text);

        s.argv = {self_exe, "--probe", "tcp-connect", "22"};
        RunResult r_22 = run_walled(s);
        CHECK(r_22.launched && r_22.exit_code == 21);
        CHECK_DETAIL(r_22.stdout_text.find("CONNECT_ERRNO=" + std::to_string(EPERM)) != std::string::npos ||
                         r_22.stdout_text.find("CONNECT_ERRNO=" + std::to_string(EACCES)) != std::string::npos,
                     r_22.stdout_text);

        s.argv = {self_exe, "--probe", "tcp-connect", std::to_string(blocked_port)};
        RunResult r_blk = run_walled(s);
        CHECK(r_blk.launched && r_blk.exit_code == 21);
        CHECK_DETAIL(r_blk.stdout_text.find("CONNECT_ERRNO=" + std::to_string(EPERM)) != std::string::npos ||
                         r_blk.stdout_text.find("CONNECT_ERRNO=" + std::to_string(EACCES)) != std::string::npos,
                     r_blk.stdout_text);

        s.argv = {self_exe, "--probe", "udp-socket"};
        RunResult r_udp = run_walled(s);
        CHECK(r_udp.launched && (r_udp.exit_code == 22 || r_udp.exit_code == 23));
        CHECK_DETAIL(r_udp.stdout_text.find("UDP_ERRNO=" + std::to_string(EPERM)) != std::string::npos ||
                         r_udp.stdout_text.find("UDP_ERRNO=" + std::to_string(EACCES)) != std::string::npos,
                     r_udp.stdout_text);

#if defined(__linux__)
        // Verify --no-ssh with open network STILL closes port 22 TCP & MPTCP!
        WallPolicySpec s_open_nossh = base_spec();
        s_open_nossh.net_deny = false;
        s_open_nossh.net_allow.clear();
        s_open_nossh.argv = {self_exe, "--probe", "tcp-connect", "22"};
        RunResult r_l22 = run_walled(s_open_nossh);
        CHECK(r_l22.launched && r_l22.exit_code == 21 &&
              (r_l22.stdout_text.find("CONNECT_ERRNO=" + std::to_string(EPERM)) != std::string::npos ||
               r_l22.stdout_text.find("CONNECT_ERRNO=" + std::to_string(EACCES)) != std::string::npos));

        s_open_nossh.argv = {self_exe, "--probe", "mptcp-socket"};
        RunResult r_mptcp = run_walled(s_open_nossh);
        CHECK(r_mptcp.launched && r_mptcp.exit_code == 24 &&
              r_mptcp.stdout_text.find("MPTCP_ERRNO=" + std::to_string(EPERM)) != std::string::npos);
#endif
    }

    // 7) Pre-flight root walk & secret refused BEFORE spawn.
    {
        WallPolicySpec s = base_spec();
        s.argv = {self_exe, "--probe", "env-check"};
        s.shell_line_to_check = "find / -name secret";
        RunResult r = run_walled(s);
        CHECK(!r.launched && contains_code(r.plan.refusals, "root_walk_refused"));

        s.shell_line_to_check.clear();
        s.explicit_env.push_back("MY_SECRET=ghp_1234567890abcdef1234567890");
        RunResult rs = run_walled(s);
        CHECK(!rs.launched && contains_code(rs.plan.refusals, "secret_in_env_or_argv"));
    }

    ::close(listener);
}

}  // namespace

// The Seatbelt profile's Mach services are v1.0.80's, name for name (tools/sandbox/darwin.sb.tmpl): libinfo, logger
// and trustd.agent always; the resolver's dnssd and configd only with egress ports (v1's driver profiles); never
// com.apple.SecurityServer (securityd, the user's Keychain; v1 #1823). Live on macOS: a walled lookup of
// SecurityServer fails where the same lookup unwalled succeeds, and a granted service still answers walled.
void test_darwin_mach_lookup_is_v1s(const std::string& base) {
    std::printf("-- macOS mach-lookup allow-list is v1.0.80's (no com.apple.SecurityServer)\n");
    const std::string login_home = base + "/mach_alice";
    const std::string ai_home = login_home + "/emma";
    const std::string tmp_dir = base + "/mach_tmp";
    fs::create_directories(ai_home);
    fs::create_directories(tmp_dir);
    HostCapabilities mac;
    mac.os = TargetOS::macos;
    mac.arch = CpuArch::arm64;
    mac.sandbox_exec_available = true;
    auto spec = [&]() {
        WallPolicySpec s;
        s.role = SeatRole::ai;
        s.login_home = login_home;
        s.ai_home = ai_home;
        s.tmp_dir = tmp_dir;
        s.cwd = ai_home;
        s.net_deny = true;
        s.preflight_command = false;
        s.argv = {"/bin/sh"};
        return s;
    };
    auto global_names = [](const std::string& text) {
        std::vector<std::string> out;
        const std::string key = "(global-name \"";
        for (std::size_t at = text.find(key); at != std::string::npos; at = text.find(key, at + 1)) {
            const std::size_t b = at + key.size();
            out.push_back(text.substr(b, text.find('"', b) - b));
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    auto count = [](const std::string& text, const std::string& needle) {
        std::size_t n = 0;
        for (std::size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n;
        return n;
    };
    const std::vector<std::string> v1_base = {"com.apple.system.logger", "com.apple.system.opendirectoryd.libinfo",
                                              "com.apple.trustd.agent"};
    {
        const WallPlan p = build_plan(spec(), mac);
        CHECK(p.ok());
        CHECK(global_names(p.darwin.profile_text) == v1_base);
        CHECK(count(p.darwin.profile_text, "(allow mach-lookup") == 1);
        CHECK(count(p.darwin.profile_text, "(allow mach-lookup)") == 0);
        CHECK(p.darwin.profile_text.find("SecurityServer") == std::string::npos);
    }
    {
        WallPolicySpec s = spec();
        s.net_egress_tcp = {443};
        s.allow_gpu = true;
        const WallPlan p = build_plan(s, mac);
        CHECK(p.ok());
        std::vector<std::string> want = v1_base;
        want.push_back("com.apple.SystemConfiguration.configd");
        want.push_back("com.apple.dnssd.service");
        std::sort(want.begin(), want.end());
        CHECK(global_names(p.darwin.profile_text) == want);
        CHECK(count(p.darwin.profile_text, "(allow mach-lookup") == 3);  // base, resolver, Metal XPC
        CHECK(count(p.darwin.profile_text, "(allow mach-lookup)") == 0);
        CHECK(p.darwin.profile_text.find("SecurityServer") == std::string::npos);
    }
#if defined(__APPLE__)
    {
        const std::string self_exe = self_executable_path();
        CHECK(!self_exe.empty());
        // The fault must be real: unwalled, this process reaches securityd's service.
        mach_port_t port = MACH_PORT_NULL;
        const kern_return_t open_kr = ::bootstrap_look_up(bootstrap_port, "com.apple.SecurityServer", &port);
        CHECK_DETAIL(open_kr == KERN_SUCCESS, "unwalled lookup of com.apple.SecurityServer kr=" + std::to_string(open_kr));
        if (open_kr == KERN_SUCCESS) ::mach_port_deallocate(mach_task_self(), port);

        WallPolicySpec s = spec();
        s.extra_read_dirs = {fs::path(self_exe).parent_path().generic_string()};
        s.argv = {self_exe, "--probe", "mach-lookup", "com.apple.SecurityServer"};
        const RunResult denied = run_walled(s);
        CHECK_DETAIL(denied.launched && denied.exit_code == 30 &&
                         denied.stdout_text.find("LOOKUP_KR=") != std::string::npos,
                     denied.stdout_text + denied.stderr_text);
        s.argv = {self_exe, "--probe", "mach-lookup", "com.apple.system.logger"};
        const RunResult granted = run_walled(s);
        CHECK_DETAIL(granted.launched && granted.exit_code == 0 &&
                         granted.stdout_text.find("LOOKUP_OK") != std::string::npos,
                     granted.stdout_text + granted.stderr_text);
    }
#endif
}

int main(int argc, char** argv) {
    int probe = probe_child_main(argc, argv);
    if (probe >= 0) return probe;
#if defined(__APPLE__)
    if (argc == 3 && std::strcmp(argv[1], "--darwin-executable-mapping") == 0) {
        test_darwin_executable_mapping(argv[2]);
        return wall_check::finish("app_wall_darwin_executable_mapping_test");
    }
#endif

    const std::string base = fs::absolute("wall_test_root").generic_string();
    fs::remove_all(base);
    fs::create_directories(base);

    test_wall_floor_and_command_preflight(base);
    test_darwin_ioctl_is_limited_to_null(base);
    test_secret_guard_and_policy_refusals(base);
    test_egress_ports_and_deny_write_plans(base);
    test_darwin_metal_toolchain_cryptex_reads(base);
    const std::string live_base = "/tmp/nexus-wall-live-" + std::to_string(
#if !defined(_WIN32)
        static_cast<long>(::getpid())
#else
        0L
#endif
    );
    fs::remove_all(live_base);
    fs::create_directories(live_base);
    test_live_kernel_wall_probes(live_base);
    test_darwin_mach_lookup_is_v1s(live_base);
    fs::remove_all(live_base);
    {
        std::string smuggled = "/Users/person/work/seat/ok";
        smuggled.push_back('\0');
        smuggled += "/../../../../etc/passwd";
        CHECK(!check_command_line("cat " + smuggled, "/Users/person/work/seat",
                                  "/Users/person/work/seat", "/Users/person").ok);
        CHECK(!check_exec_argv({"/bin/cat", smuggled}, "/Users/person/work/seat",
                               "/Users/person/work/seat", "/Users/person").ok);
    }
    // F1 + F2 + F3 Slice 2 audit regression suite:
    // - <ai_home>/docs symlink -> ~/Documents rejected by wallFloor & build_plan
    // - /Users/person/.SSH and Unicode/APFS case-folded variants rejected
    // - grant-inside-deny rejected on Linux Landlock AND macOS
    // - inherited FDs > 1024 closed across full RLIMIT_NOFILE range while --dial-fd stays open
    {
        const std::string f_base = base + "/slice2_f1_f3";
        const std::string login_h = f_base + "/Users/person";
        const std::string ai_h = f_base + "/workspaces/emma";
        const std::string docs_real = login_h + "/Documents";
        const std::string denied_root = f_base + "/secret_vault";
        const std::string grant_sub = denied_root + "/inner";
        fs::create_directories(docs_real);
        fs::create_directories(login_h + "/.ssh");
        fs::create_directories(ai_h);
        fs::create_directories(grant_sub);
#if !defined(_WIN32)
        const std::string sym_docs = ai_h + "/docs";
        CHECK(::symlink(docs_real.c_str(), sym_docs.c_str()) == 0);

        std::vector<std::string> dropped;
        const auto kept_sym = wall_floor({sym_docs, login_h + "/.SSH", login_h + "/DOCUMENTS"},
                                         ai_h, login_h, {}, &dropped);
        CHECK(kept_sym.empty());
        CHECK(dropped.size() == 3);

        // macOS APFS case-folded deny check (/Users/person/.SSH vs ~/.ssh) + symlink canonicalization:
        HostCapabilities mac_host;
        mac_host.os = TargetOS::macos;
        mac_host.sandbox_exec_available = true;
        WallPolicySpec mspec;
        mspec.role = SeatRole::ai;
        mspec.seat_name = "emma";
        mspec.login_home = login_h;
        mspec.ai_home = ai_h;
        mspec.extra_read_dirs = {sym_docs};
        mspec.argv = {"/bin/echo", "hi"};
        const WallPlan mplan = build_plan(mspec, mac_host);
        CHECK(!mplan.ok());

        // Linux grant-inside-deny (grant_sub inside denied_root) MUST refuse!
        HostCapabilities lin_host;
        lin_host.os = TargetOS::linux_os;
        lin_host.landlock_available = true;
        lin_host.landlock_abi = 6;
        lin_host.seccomp_available = true;
        WallPolicySpec lspec;
        lspec.role = SeatRole::ai;
        lspec.seat_name = "emma";
        lspec.login_home = login_h;
        lspec.ai_home = ai_h;
        lspec.deny_dirs = {denied_root};
        lspec.extra_read_dirs = {grant_sub};
        lspec.argv = {"/bin/echo", "hi"};
        const WallPlan lplan = build_plan(lspec, lin_host);
        CHECK(!lplan.ok());
        CHECK(contains_code(lplan.refusals, "grant_inside_deny"));

        // F3: High FD > 1024 closed while explicit dial_fd > 1024 is preserved!
        const std::string self_bin = self_executable_path();
        if (!self_bin.empty()) {
            int p_leak[2]{-1, -1};
            int p_dial[2]{-1, -1};
            CHECK(::pipe(p_leak) == 0);
            CHECK(::pipe(p_dial) == 0);
            int high_leak = 1088;
            int high_dial = 1089;
            if (::dup2(p_leak[0], high_leak) < 0) {
                high_leak = p_leak[0];
                high_dial = p_dial[0];
            } else {
                CHECK(::dup2(p_dial[0], high_dial) == high_dial);
                ::close(p_leak[0]);
                ::close(p_dial[0]);
            }
            WallPolicySpec fspec;
            fspec.role = SeatRole::admin;
            fspec.admin_unwalled = true;
            fspec.seat_name = "admin";
            fspec.cwd = ai_h;
            fspec.dial_fds = {high_dial};
            fspec.argv = {self_bin, "--probe", "check-fds",
                          std::to_string(high_leak), std::to_string(high_dial)};
            const RunResult rr = run_walled(fspec, default_secret_detector(), true);
            ::close(high_leak);
            ::close(high_dial);
            ::close(p_leak[1]);
            ::close(p_dial[1]);
            CHECK(rr.plan.ok());
            CHECK(rr.launched && rr.exit_code == 0);
            CHECK(rr.stdout_text.find("FDS_OK") != std::string::npos);
        }
#endif
    }
    // Security H2 / fable-whole H11: macOS Seatbelt profile injection via argv[0] symlink & opt_roots.
    {
        std::printf("-- Seatbelt SBPL profile injection refused (security.md H2 / fable-whole.md H11)\n");
        const std::string sb_root = (fs::temp_directory_path() / ("nexus-wall-h2-" + std::to_string(::getpid()))).string();
        const std::string sb_home = sb_root + "/ai";
        const std::string sb_tmp = sb_root + "/tmp";
        fs::remove_all(sb_root);
        fs::create_directories(sb_home);
        fs::create_directories(sb_tmp);

        HostCapabilities mac_host;
        mac_host.os = TargetOS::macos;
        mac_host.arch = CpuArch::arm64;
        mac_host.sandbox_exec_available = true;

        auto has_code = [](const WallPlan& pl, const std::string& code) {
            for (const Refusal& r : pl.refusals) {
                if (r.code == code) return true;
            }
            return false;
        };

#if !defined(_WIN32)
        // 1. Exact H2/H11 exploit: symlink in ai_home whose filename injects `(allow default)` into SBPL.
        const std::string evil_link = sb_home + "/x\"))(allow default)(allow file-read* (literal \"y";
        const int sym_rc = ::symlink("/bin/sh", evil_link.c_str());
        CHECK(sym_rc == 0);
        {
            WallPolicySpec sp;
            sp.role = SeatRole::ai;
            sp.seat_name = "emma";
            sp.login_home = sb_root;
            sp.ai_home = sb_home;
            sp.tmp_dir = sb_tmp;
            sp.cwd = sb_home;
            sp.argv = {evil_link, "-c", "true"};
            const WallPlan pl = build_plan(sp, mac_host);
            CHECK(!pl.ok());
            CHECK(has_code(pl, "bad_path"));
            CHECK(pl.darwin.profile_text.find("(allow default)") == std::string::npos);
        }

        // 2. Backslash & newline control chars in argv[0] symlink.
        const std::string evil_ctrl = sb_home + "/bs\\nl\nlink";
        CHECK(::symlink("/bin/sh", evil_ctrl.c_str()) == 0);
        {
            WallPolicySpec sp;
            sp.role = SeatRole::ai;
            sp.seat_name = "emma";
            sp.login_home = sb_root;
            sp.ai_home = sb_home;
            sp.tmp_dir = sb_tmp;
            sp.cwd = sb_home;
            sp.argv = {evil_ctrl, "-c", "true"};
            const WallPlan pl = build_plan(sp, mac_host);
            CHECK(!pl.ok());
            CHECK(has_code(pl, "bad_path"));
            CHECK(pl.darwin.profile_text.find("nl\nlink") == std::string::npos);
        }
#endif

        // 3. Injection via HostCapabilities::darwin_opt_roots must also be refused at the SBPL sink.
        {
            HostCapabilities bad_host = mac_host;
            bad_host.darwin_opt_roots = {"/opt/x\"))(allow default)(subpath \"/y"};
            WallPolicySpec sp;
            sp.role = SeatRole::ai;
            sp.seat_name = "emma";
            sp.login_home = sb_root;
            sp.ai_home = sb_home;
            sp.tmp_dir = sb_tmp;
            sp.cwd = sb_home;
            sp.argv = {"/bin/sh", "-c", "true"};
            const WallPlan pl = build_plan(sp, bad_host);
            CHECK(!pl.ok());
            CHECK(has_code(pl, "bad_path"));
            CHECK(pl.darwin.profile_text.find("(allow default)") == std::string::npos);
        }

        // 4. Unsafe characters in deny_sockets must also be refused with bad_path and cleared profile.
        {
            WallPolicySpec sp;
            sp.role = SeatRole::ai;
            sp.seat_name = "emma";
            sp.login_home = sb_root;
            sp.ai_home = sb_home;
            sp.tmp_dir = sb_tmp;
            sp.cwd = sb_home;
            sp.deny_sockets = {"/var/run/x\")(allow default)\n"};
            sp.argv = {"/bin/sh", "-c", "true"};
            const WallPlan pl = build_plan(sp, mac_host);
            CHECK(!pl.ok());
            CHECK(has_code(pl, "bad_path"));
            CHECK(pl.darwin.profile_text.empty());
            CHECK(pl.darwin.params.empty());
        }

        fs::remove_all(sb_root);
    }

    // LinuxWallPlan serialize/deserialize round-trip & malformed rejection (drivers.md C5).
    {
        LinuxWallPlan lp;
        lp.abi = 5;
        lp.handled_fs = 0x1fffull;
        lp.handled_net = 2ull;
        lp.scoped = 1ull;
        lp.rules.push_back({"/usr", 5ull, true});
        lp.rules.push_back({"/tmp/work", 7ull, false});
        lp.connect_ports.push_back(8080);
        lp.seccomp_program.push_back({0x20, 0, 0, 4});
        lp.seccomp_program.push_back({0x06, 0, 0, 0x7fff0000u});
        std::string enc;
        std::string perr;
        CHECK(serialize_linux_plan(lp, enc, &perr));
        LinuxWallPlan dec;
        CHECK(deserialize_linux_plan(enc, dec, &perr));
        CHECK(dec.seccomp_required);
        CHECK(dec.abi == 5 && dec.handled_fs == 0x1fffull && dec.handled_net == 2ull && dec.scoped == 1ull);
        CHECK(dec.rules.size() == 2 && dec.rules[0].path == "/usr" && dec.rules[0].must);
        CHECK(dec.connect_ports.size() == 1 && dec.connect_ports[0] == 8080);
        CHECK(dec.seccomp_program.size() == 2 && dec.seccomp_program[1].k == 0x7fff0000u);

        LinuxWallPlan bad;
        CHECK(!deserialize_linux_plan("GARBAGE\n", bad, &perr));
        CHECK(!deserialize_linux_plan("NXWALL1\nR\t5\t1\trelative/path\nEND\n", bad, &perr));
        CHECK(!deserialize_linux_plan("NXWALL1\nabi=5\n", bad, &perr));

        // Reversed witnesses for the plan as a choke point (PR #1270, third read).
        // (a) A rule path with a line or field separator, or any control character, never serialises.
        for (const std::string& hostile : {std::string("/tmp/z\nEND"), std::string("/tmp/y\nP\t5432"),
                                           std::string("/tmp/t\tab"), std::string("/tmp/d\x7f"),
                                           std::string("/tmp/c\r")}) {
            LinuxWallPlan h = lp;
            h.rules.push_back({hostile, 7ull, false});
            std::string out;
            CHECK(!serialize_linux_plan(h, out, &perr) && out.empty());
        }
        {
            LinuxWallPlan h = lp;
            h.rules.push_back({"relative", 7ull, false});
            std::string out;
            CHECK(!serialize_linux_plan(h, out, &perr));
        }
        // (b) A required seccomp program that is empty never serialises; an explicit sec=0 plan round-trips.
        {
            LinuxWallPlan h = lp;
            h.seccomp_program.clear();
            std::string out;
            CHECK(!serialize_linux_plan(h, out, &perr));
            h.seccomp_required = false;
            CHECK(serialize_linux_plan(h, out, &perr));
            LinuxWallPlan d2;
            CHECK(deserialize_linux_plan(out, d2, &perr) && !d2.seccomp_required && d2.seccomp_program.empty());
        }
        // (c) A truncated or rewritten plan fails to parse: an END injected before the seccomp section, a dropped rule,
        //     an added port, a plan with no counts, a required plan stripped of its program with counts forged to match.
        {
            const std::size_t first_b = enc.find("\nB\t");
            CHECK(first_b != std::string::npos);
            const std::string cut = enc.substr(0, first_b + 1) + "END\n";
            CHECK(!deserialize_linux_plan(cut, bad, &perr));
            CHECK(perr.find("counts") != std::string::npos);
            const std::string with_tail = enc.substr(0, first_b + 1) + "END\n" + enc.substr(first_b + 1);
            CHECK(!deserialize_linux_plan(with_tail, bad, &perr));
            std::string dropped = enc;
            const std::size_t r1 = dropped.find("R\t");
            dropped.erase(r1, dropped.find('\n', r1) - r1 + 1);
            CHECK(!deserialize_linux_plan(dropped, bad, &perr));
            std::string added = enc;
            added.insert(added.find("END\n"), "P\t5432\n");
            CHECK(!deserialize_linux_plan(added, bad, &perr));
            std::string nocounts = enc;
            const std::size_t n0 = nocounts.find("\nn=");
            nocounts.erase(n0 + 1, nocounts.find('\n', n0 + 1) - n0);
            CHECK(!deserialize_linux_plan(nocounts, bad, &perr));
            std::string nosec = enc;
            const std::size_t s0 = nosec.find("\nsec=1");
            nosec.erase(s0 + 1, 6);
            CHECK(!deserialize_linux_plan(nosec, bad, &perr));
            std::string forged = "NXWALL1\nabi=5\nhfs=8191\nhnet=2\nscp=1\nsec=1\nn=1,0,0,0\nR\t5\t1\t/usr\nEND\n";
            CHECK(!deserialize_linux_plan(forged, bad, &perr));
            CHECK(perr.find("seccomp") != std::string::npos);
        }
        // (e) The parser on its own terms (PR #1270 clearing review, note 3): it refuses what the serialiser never
        //     emits even when the counts still match, so it holds without trusting the carrier.
        {
            // A rule path is the last field of an R line: put a byte inside the first rule's path, counts untouched.
            auto with_path_byte = [&](char byte) {
                std::string t = enc;
                const std::size_t r = t.find("R\t");
                const std::size_t path_at = t.find('/', r);
                t.insert(path_at + 2, 1, byte);
                return t;
            };
            // NUL in a rule path (std::string carries it; a C string would cut the path short).
            const std::string nul = with_path_byte('\0');
            CHECK(nul.size() == enc.size() + 1);
            CHECK(!deserialize_linux_plan(nul, bad, &perr));
            CHECK(perr.find("control character") != std::string::npos);
            // Tab in a rule path (the field separator: the parser would take it as part of the path).
            CHECK(!deserialize_linux_plan(with_path_byte('\t'), bad, &perr));
            CHECK(perr.find("control character") != std::string::npos);
            // Every other control byte too.
            for (char byte : {'\r', '\x01', '\x1f', '\x7f'}) {
                CHECK(!deserialize_linux_plan(with_path_byte(byte), bad, &perr));
                CHECK(perr.find("control character") != std::string::npos);
            }
            // A duplicated header line, each one, in place, same value: refused, not last-wins.
            for (const char* key : {"abi=", "hfs=", "hnet=", "scp=", "sec=", "n="}) {
                std::string t = enc;
                const std::size_t at = t.find(std::string("\n") + key) + 1;
                const std::size_t eol = t.find('\n', at);
                t.insert(eol + 1, t.substr(at, eol - at + 1));
                CHECK(!deserialize_linux_plan(t, bad, &perr));
                CHECK(perr.find("duplicated header line") != std::string::npos);
            }
            // A duplicated sec= line that flips the value, the way a last-wins parser would be fooled.
            {
                std::string t = enc;
                t.insert(t.find("\nn=") + 1, "sec=0\n");
                CHECK(!deserialize_linux_plan(t, bad, &perr));
                CHECK(perr.find("duplicated header line") != std::string::npos);
            }
            // Anything else the serialiser never writes, with counts and values still valid.
            auto noncanonical = [&](const std::string& t) {
                LinuxWallPlan d;
                CHECK(t != enc);
                CHECK(!deserialize_linux_plan(t, d, &perr));
                CHECK(perr.find("canonical") != std::string::npos);
                CHECK(d.rules.empty() && d.seccomp_program.empty());
            };
            {  // a leading zero
                std::string t = enc;
                t.replace(t.find("abi=5"), 5, "abi=05");
                noncanonical(t);
            }
            {  // headers out of order
                std::string t = enc;
                const std::size_t a = t.find("abi=");
                const std::size_t h = t.find("hfs=");
                const std::string abi_line = t.substr(a, h - a);
                t.erase(a, abi_line.size());
                t.insert(t.find("hnet="), abi_line);
                noncanonical(t);
            }
            {  // a header left out
                std::string t = enc;
                const std::size_t a = t.find("scp=");
                t.erase(a, t.find('\n', a) - a + 1);
                noncanonical(t);
            }
            {  // sections out of order: the port before the rules
                std::string t = enc;
                const std::size_t pa = t.find("P\t");
                const std::string pline = t.substr(pa, t.find('\n', pa) - pa + 1);
                t.erase(pa, pline.size());
                t.insert(t.find("R\t"), pline);
                noncanonical(t);
            }
            {  // no newline after END
                noncanonical(enc.substr(0, enc.size() - 1));
            }
            {  // a keep fd below 3 is never written; above, one F line per fd, after the seccomp section
                LinuxWallPlan k = lp;
                k.keep_fds = {7};
                std::string ke;
                CHECK(serialize_linux_plan(k, ke, &perr));
                LinuxWallPlan kd;
                CHECK(deserialize_linux_plan(ke, kd, &perr) && kd.keep_fds.size() == 1 && kd.keep_fds[0] == 7);
                std::string t = ke;
                const std::size_t fa = t.find("F\t");
                const std::string fline = t.substr(fa, t.find('\n', fa) - fa + 1);
                t.erase(fa, fline.size());
                t.insert(t.find("B\t"), fline);
                noncanonical(t);
            }
            // The plan as written still parses, after all of that.
            LinuxWallPlan again;
            CHECK(deserialize_linux_plan(enc, again, &perr));
        }
        // (d) The planner refuses a hostile name before it reaches the plan.
        {
            WallPolicySpec s;
            s.role = SeatRole::ai;
            s.login_home = "/tmp/nx-hostile/alice";
            s.ai_home = "/tmp/nx-hostile/alice/emma";
            s.tmp_dir = "/tmp/nx-hostile/tmp";
            s.cwd = s.ai_home;
            s.net_deny = true;
            s.preflight_command = false;
            s.argv = {"/bin/sh"};
            s.extra_read_dirs = {"/tmp/nx-hostile/x\nEND"};
            HostCapabilities lin;
            lin.os = TargetOS::linux_os;
            lin.arch = CpuArch::x86_64;
            lin.landlock_available = true;
            lin.landlock_abi = 6;
            lin.seccomp_available = true;
            CHECK(!build_plan(s, lin).ok());
        }
    }
#if !defined(_WIN32)
    // Walled child must restore SIGPIPE to SIG_DFL (never inherit SIG_IGN from parent engine).
    {
        struct sigaction ign{};
        ign.sa_handler = SIG_IGN;
        sigemptyset(&ign.sa_mask);
        struct sigaction prev{};
        CHECK(::sigaction(SIGPIPE, &ign, &prev) == 0);

        const ScopedUniqueTempDir wroot_guard("nexus_wall_sigpipe_test");
        const fs::path wroot = wroot_guard.path;
        fs::create_directories(wroot / "home");
        fs::create_directories(wroot / "tmp");
        WallPolicySpec sp;
        sp.role = SeatRole::admin;
        sp.seat_name = "admin";
        sp.login_home = wroot.string();
        sp.ai_home = (wroot / "home").string();
        sp.tmp_dir = (wroot / "tmp").string();
        sp.cwd = (wroot / "home").string();
        sp.preflight_command = false;
        sp.argv = {"/bin/sh", "-c", "kill -PIPE $$; echo SURVIVED"};
        const RunResult rr = run_walled(sp, default_secret_detector(), true);
        (void)::sigaction(SIGPIPE, &prev, nullptr);
        CHECK(rr.plan.ok());
        CHECK(rr.stdout_text.find("SURVIVED") == std::string::npos);
        CHECK(rr.exit_code != 0);
        fs::remove_all(wroot);
    }
#endif

    // Swap Row 2.1 (Audit 01 M-1/M-2 + ~/.nexus/core & NEXUS_CORE_HOME floor):
    //   1) linux_system_roots() never includes /proc; Linux plan grants /proc/self (must=true) + linux_proc_ro_files() (READ_FILE).
    //   2) wall_floor & build_plan refuse /proc and /proc/<pid> grants.
    //   3) TMPDIR, TMP, and TEMP in plan.env are pinned to spec.tmp_dir for walled seats.
    //   4) <login_home>/.nexus/core and NEXUS_CORE_HOME are in plan.deny_dirs, rejected by wall_floor/check_command_line,
    //      and ancestor write grants overlapping them are refused on both macOS and Linux.
    //   5) On Linux Landlock, live run_walled allows /proc/self/status, /proc/cpuinfo, /proc/meminfo while denying
    //      opendir("/proc"), /proc/1/cmdline, and /proc/<outside_pid>/environ.
    {
        std::printf("-- row 2.1: /proc/self + short-list, TMP/TEMP pinning, and ~/.nexus/core + NEXUS_CORE_HOME floor\n");
        const auto& lroots = linux_system_roots();
        CHECK(std::find(lroots.begin(), lroots.end(), "/proc") == lroots.end());
        const auto& lproc = linux_proc_ro_files();
        CHECK(std::find(lproc.begin(), lproc.end(), "/proc/cpuinfo") != lproc.end());
        CHECK(std::find(lproc.begin(), lproc.end(), "/proc/meminfo") != lproc.end());

        const ScopedUniqueTempDir r21_guard("nexus_wall_row21_test");
        const fs::path r21 = r21_guard.path;
        const fs::path login_h = r21 / "login";
        const fs::path ai_h = login_h / "emma";
        const fs::path tmp_h = r21 / "tmp" / "emma";
        const fs::path nx_core = login_h / ".nexus" / "core";
        const fs::path ext_parent = r21 / "ext_root";
        const fs::path ext_core = ext_parent / "custom_core";
        for (const auto& d : {ai_h, tmp_h, nx_core, ext_core}) fs::create_directories(d);

        HostCapabilities lin_hc;
        lin_hc.os = TargetOS::linux_os;
        lin_hc.arch = CpuArch::x86_64;
        lin_hc.landlock_available = true;
        lin_hc.landlock_abi = 6;
        lin_hc.seccomp_available = true;

        HostCapabilities mac_hc;
        mac_hc.os = TargetOS::macos;
        mac_hc.arch = CpuArch::arm64;

        WallPolicySpec sp;
        sp.role = SeatRole::ai;
        sp.seat_name = "emma";
        sp.login_home = login_h.string();
        sp.ai_home = ai_h.string();
        sp.tmp_dir = tmp_h.string();
        sp.cwd = ai_h.string();
        sp.net_deny = true;
        sp.preflight_command = false;
        sp.argv = {"/bin/sh"};
        sp.caller_env = {"PATH=/usr/bin:/bin", "TMP=/tmp", "TEMP=/var/tmp",
                         "NEXUS_CORE_HOME=" + ext_core.string()};
        sp.pass_env = {"TMP", "TEMP"};
        sp.explicit_env = {"TMP=/tmp/escape", "TEMP=/tmp/escape2"};

        const WallPlan lp = build_plan(sp, lin_hc);
        CHECK(lp.ok());
        bool saw_whole_proc = false;
        bool saw_proc_self = false;
        bool saw_cpuinfo_ro = false;
        for (const auto& ru : lp.linux_plan.rules) {
            if (ru.path == "/proc") saw_whole_proc = true;
            if (ru.path == "/proc/self" && ru.must) saw_proc_self = true;
            if (ru.path == "/proc/cpuinfo" && !ru.must && ru.access == (1ull << 2)) saw_cpuinfo_ro = true;
        }
        CHECK(!saw_whole_proc);
        CHECK(saw_proc_self);
        CHECK(saw_cpuinfo_ro);

        const std::string canon_tmp = fs::canonical(tmp_h).string();
        auto env_val = [&](const std::vector<std::string>& env, const std::string& key) -> std::string {
            const std::string pfx = key + "=";
            for (const std::string& e : env) {
                if (e.rfind(pfx, 0) == 0) return e.substr(pfx.size());
            }
            return {};
        };
        CHECK(env_val(lp.env, "TMPDIR") == canon_tmp);
        CHECK(env_val(lp.env, "TMP") == canon_tmp);
        CHECK(env_val(lp.env, "TEMP") == canon_tmp);

        const std::string canon_nx_core = fs::canonical(nx_core).string();
        const std::string canon_ext_core = fs::canonical(ext_core).string();
        CHECK(std::find(lp.deny_dirs.begin(), lp.deny_dirs.end(), canon_nx_core) != lp.deny_dirs.end());
        CHECK(std::find(lp.deny_dirs.begin(), lp.deny_dirs.end(), canon_ext_core) != lp.deny_dirs.end());

        const fs::path custom_app_root_parent = r21 / "opt_sup";
        const fs::path custom_app_root = custom_app_root_parent / "custom-core";
        fs::create_directories(custom_app_root);
        const std::string canon_custom_app_root = fs::canonical(custom_app_root).string();

        sp.core_root = custom_app_root.string();
        const WallPlan lp_cr = build_plan(sp, lin_hc);
        CHECK(lp_cr.ok());
        CHECK(std::find(lp_cr.deny_dirs.begin(), lp_cr.deny_dirs.end(), canon_custom_app_root) != lp_cr.deny_dirs.end());

        const WallPlan mp = build_plan(sp, mac_hc);
        CHECK(mp.ok());
        CHECK(std::find(mp.deny_dirs.begin(), mp.deny_dirs.end(), canon_nx_core) != mp.deny_dirs.end());
        CHECK(std::find(mp.deny_dirs.begin(), mp.deny_dirs.end(), canon_ext_core) != mp.deny_dirs.end());
        CHECK(std::find(mp.deny_dirs.begin(), mp.deny_dirs.end(), canon_custom_app_root) != mp.deny_dirs.end());
        // Verify macOS Seatbelt profile denies unlink on every write grant root after the write allows.
        {
            const std::size_t allow_w0 = mp.darwin.profile_text.find("(allow file-read* file-write* (subpath (param \"WRITE0\")))");
            const std::size_t allow_w1 = mp.darwin.profile_text.find("(allow file-read* file-write* (subpath (param \"WRITE1\")))");
            const std::size_t deny_u0 = mp.darwin.profile_text.find("(deny file-write-unlink (literal (param \"WRITE0\")))");
            const std::size_t deny_u1 = mp.darwin.profile_text.find("(deny file-write-unlink (literal (param \"WRITE1\")))");
            CHECK(allow_w0 != std::string::npos && allow_w1 != std::string::npos);
            CHECK(deny_u0 != std::string::npos && deny_u1 != std::string::npos);
            CHECK(deny_u0 > allow_w1 && deny_u1 > allow_w1);
        }

        // Refusals: /proc grant, ~/.nexus/core grant, NEXUS_CORE_HOME grant, explicit core_root grant (without NEXUS_CORE_HOME),
        // ancestor write grant over core_root, and ai_home / tmp_dir violating wall_floor (e.g. ~/Documents).
        {
            WallPolicySpec bad_proc = sp;
            bad_proc.extra_read_dirs = {"/proc"};
            CHECK(!build_plan(bad_proc, lin_hc).ok());
        }
        {
            WallPolicySpec bad_core_ro = sp;
            bad_core_ro.extra_read_dirs = {nx_core.string()};
            CHECK(!build_plan(bad_core_ro, lin_hc).ok());
            CHECK(!build_plan(bad_core_ro, mac_hc).ok());
        }
        {
            WallPolicySpec bad_cr_only = sp;
            bad_cr_only.caller_env.clear();
            bad_cr_only.extra_read_dirs = {custom_app_root.string()};
            CHECK(!build_plan(bad_cr_only, lin_hc).ok());
            CHECK(!build_plan(bad_cr_only, mac_hc).ok());
            WallPolicySpec bad_cr_anc = sp;
            bad_cr_anc.caller_env.clear();
            bad_cr_anc.ai_home = custom_app_root_parent.string();
            bad_cr_anc.cwd = custom_app_root_parent.string();
            CHECK(!build_plan(bad_cr_anc, lin_hc).ok());
            CHECK(!build_plan(bad_cr_anc, mac_hc).ok());
        }
        {
            const fs::path docs_dir = login_h / "Documents";
            fs::create_directories(docs_dir);
            WallPolicySpec bad_docs_ai = sp;
            bad_docs_ai.ai_home = docs_dir.string();
            bad_docs_ai.cwd = docs_dir.string();
            CHECK(!build_plan(bad_docs_ai, lin_hc).ok());
            CHECK(!build_plan(bad_docs_ai, mac_hc).ok());
            WallPolicySpec bad_docs_tmp = sp;
            bad_docs_tmp.tmp_dir = docs_dir.string();
            CHECK(!build_plan(bad_docs_tmp, lin_hc).ok());
            CHECK(!build_plan(bad_docs_tmp, mac_hc).ok());
        }
        {
            WallPolicySpec bad_ext_rw = sp;
            bad_ext_rw.extra_write_dirs = {ext_core.string()};
            CHECK(!build_plan(bad_ext_rw, lin_hc).ok());
            CHECK(!build_plan(bad_ext_rw, mac_hc).ok());
        }
        {
            WallPolicySpec bad_anc_rw = sp;
            bad_anc_rw.ai_home = ext_parent.string();
            bad_anc_rw.cwd = ext_parent.string();
            CHECK(!build_plan(bad_anc_rw, lin_hc).ok());
            CHECK(!build_plan(bad_anc_rw, mac_hc).ok());
        }
        CHECK(!check_command_line("ls ~/.nexus/core", ai_h.string(), ai_h.string(), login_h.string(), tmp_h.string()).ok);
        CHECK(!check_command_line("ls " + custom_app_root.string(), ai_h.string(), ai_h.string(), login_h.string(),
                                  tmp_h.string(), custom_app_root.string()).ok);

#if defined(__APPLE__) || defined(__linux__)
        const HostCapabilities live_hc = probe_host_wall();
        const bool can_run_live =
#if defined(__APPLE__)
            live_hc.sandbox_exec_available;
#else
            (live_hc.landlock_available && live_hc.seccomp_available);
#endif
        if (can_run_live) {
            const std::string self_exe = self_executable_path();
            const fs::path bin_parent = fs::path(self_exe).parent_path();
            WallPolicySpec lsp;
            lsp.role = SeatRole::ai;
            lsp.seat_name = "emma";
            lsp.login_home = login_h.string();
            lsp.core_root = custom_app_root.string();
            lsp.ai_home = ai_h.string();
            lsp.tmp_dir = tmp_h.string();
            lsp.cwd = ai_h.string();
            lsp.extra_read_dirs = {bin_parent.string()};
            lsp.net_deny = true;
            lsp.preflight_command = false;
#if defined(__SANITIZE_ADDRESS__)
            lsp.explicit_env.push_back("ASAN_OPTIONS=detect_leaks=0");
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
            lsp.explicit_env.push_back("ASAN_OPTIONS=detect_leaks=0");
#endif
#endif
            // Live write-root & core_root probe on both macOS Seatbelt and Linux Landlock:
            // creating & deleting files inside W1 (ai_h) and W2 (tmp_h) succeeds; writing inside core_root,
            // rmdir(W2), and rename(W2, W1/moved_w2) are denied.
            lsp.argv = {self_exe, "--probe", "write-root-guard",
                        fs::canonical(ai_h).string(), fs::canonical(tmp_h).string(), canon_custom_app_root};
            const RunResult r_wrg = run_walled(lsp);
            CHECK_DETAIL(r_wrg.launched && r_wrg.exit_code == 0 &&
                             r_wrg.stdout_text.find("WRITE_ROOT_GUARD_OK") != std::string::npos,
                         r_wrg.stdout_text + r_wrg.stderr_text);

#if defined(__linux__)
            // Deterministic non-root check that O_PATH descriptors for /proc/<self_pid>, /proc/cpuinfo,
            // /proc/meminfo, and /proc/sys/kernel/osrelease remain pinned open across execve.
            lsp.argv = {self_exe, "--probe", "check-proc-pins"};
            const RunResult r_pins = run_walled(lsp);
            CHECK_DETAIL(r_pins.launched && r_pins.exit_code == 0 &&
                             r_pins.stdout_text.find("PROC_PINS_OK") != std::string::npos,
                         r_pins.stdout_text + r_pins.stderr_text);

            // Own /proc/self/status, /proc/cpuinfo, /proc/meminfo succeed.
            for (const char* allowed_proc : {"/proc/self/status", "/proc/cpuinfo", "/proc/meminfo"}) {
                lsp.argv = {self_exe, "--probe", "try-read", allowed_proc};
                const RunResult r_ok = run_walled(lsp);
                CHECK(r_ok.launched && r_ok.exit_code == 0);
            }
            // /proc directory listing, /proc/1/cmdline, and parent outside-wall /proc/<ppid>/environ are denied by kernel
            // (EACCES on bare-metal Landlock, EACCES or EPERM/ENOENT inside rootless container namespaces).
            lsp.argv = {self_exe, "--probe", "try-readdir", "/proc"};
            const RunResult r_dir = run_walled(lsp);
            CHECK_DETAIL(r_dir.launched && r_dir.exit_code == 12 &&
                             r_dir.stdout_text.find("READDIR_ERRNO=") != std::string::npos &&
                             r_dir.stdout_text.find("READDIR_OK") == std::string::npos,
                         r_dir.stdout_text + r_dir.stderr_text);

            const std::string parent_env = "/proc/" + std::to_string(static_cast<long>(::getpid())) + "/environ";
            for (const std::string& denied_proc : {std::string("/proc/1/cmdline"), parent_env}) {
                lsp.argv = {self_exe, "--probe", "try-read", denied_proc};
                const RunResult r_den = run_walled(lsp);
                CHECK_DETAIL(r_den.launched && r_den.exit_code == 10 &&
                                 r_den.stdout_text.find("READ_ERRNO=") != std::string::npos &&
                                 r_den.stdout_text.find("READ_OK") == std::string::npos,
                             r_den.stdout_text + r_den.stderr_text);
            }
#endif
        }
#endif
    }

    // Row 1.3: macOS Seatbelt allow_unix_sockets ordering (after DENY, before NOSOCK), ancestor metadata, and deny_sockets refusal.
    // Every path is under this test's own working directory (as the other planner checks here): the machine's temporary
    // directory and /private/var differ from one Mac to the next, and a plan names real paths.
    {
        const fs::path sroot = fs::absolute("wall_test_sock_policy");
        std::error_code sec;
        fs::remove_all(sroot, sec);
        fs::create_directories(sroot / "home" / "proj");
        fs::create_directories(sroot / "tmp");
        fs::create_directories(sroot / "sockdir");
        fs::create_directories(sroot / "blocked_tree");
        fs::create_directories(sroot / "forbidden_socks");
        const std::string real_root = fs::canonical(sroot).string();

        HostCapabilities mac_host;
        mac_host.os = TargetOS::macos;
        mac_host.arch = CpuArch::arm64;
        mac_host.sandbox_exec_available = true;

        WallPolicySpec sp;
        sp.role = SeatRole::ai;
        sp.seat_name = "emma";
        sp.login_home = (sroot / "home").string();
        sp.ai_home = (sroot / "home" / "proj").string();
        sp.tmp_dir = (sroot / "tmp").string();
        sp.cwd = (sroot / "home" / "proj").string();
        sp.deny_dirs = {real_root + "/blocked_tree"};
        sp.deny_sockets = {real_root + "/forbidden_socks"};
        sp.allow_unix_sockets = {real_root + "/sockdir/e1234-1.sock"};
        sp.preflight_command = false;
        sp.argv = {"/bin/sh", "-c", "true"};  // /bin/true is not on macOS (it is /usr/bin/true); /bin/sh is on both

        auto say_refusals = [](const WallPlan& plan) {
            for (const auto& r : plan.refusals) std::fprintf(stderr, "  refusal %s: %s\n", r.code.c_str(), r.detail.c_str());
        };
        const WallPlan ok_plan = build_plan(sp, mac_host, default_secret_detector());
        if (!ok_plan.ok()) say_refusals(ok_plan);
        CHECK(ok_plan.ok());
        const auto pos_anc =
            ok_plan.darwin.profile_text.find("(allow file-read-metadata (literal \"" + real_root + "/sockdir\"))");
        const auto pos_deny = ok_plan.darwin.profile_text.find("(param \"DENY0\")");
        const auto pos_sock = ok_plan.darwin.profile_text.find("(allow file-read-metadata network-outbound (literal (param \"SOCK0\")))");
        const auto pos_nosock = ok_plan.darwin.profile_text.find("(param \"NOSOCK0\")");
        CHECK(pos_anc != std::string::npos);
        CHECK(pos_deny != std::string::npos);
        CHECK(pos_sock != std::string::npos);
        CHECK(pos_nosock != std::string::npos);
        CHECK(pos_deny < pos_sock && pos_sock < pos_nosock);

        // Allowing a socket inside deny_sockets MUST refuse with allow_socket_inside_deny_sockets!
        sp.allow_unix_sockets = {real_root + "/forbidden_socks/seat.sock"};
        const WallPlan bad_plan = build_plan(sp, mac_host, default_secret_detector());
        CHECK(!bad_plan.ok());
        bool saw_code = false;
        for (const auto& r : bad_plan.refusals) {
            if (r.code == "allow_socket_inside_deny_sockets") saw_code = true;
        }
        if (!saw_code) say_refusals(bad_plan);
        CHECK(saw_code);
        fs::remove_all(sroot, sec);
    }

#if !defined(_WIN32)
    // Per-seat harness home, own_account_home RW grant, nested secret refusal, and Seatbelt rule order.
    {
        const fs::path mroot = fs::temp_directory_path() / "nexus_wall_m13_acct_test";
        fs::remove_all(mroot);
        fs::create_directories(mroot / "home");
        fs::create_directories(mroot / "tmp");
        fs::create_directories(mroot / ".nexus/server/harness/claude/emma/other");
        fs::create_directories(mroot / ".nexus/server/harness/claude/emma/tmp");
        fs::create_directories(mroot / ".nexus/server/harness/claude/emma/.claude");
        fs::create_directories(mroot / ".nexus/server/harness/claude/emma/.config/claude");
        for (const char* sub : {"tmp", ".claude", ".config/claude"}) fs::create_directories(mroot / ".nexus-v2/harness/claude/emma" / sub);
        fs::create_directories(mroot / ".nexus/harness/claude/emma/tmp");
        fs::create_directories(mroot / ".nexus/harness/claude/emma/.claude");
        fs::create_directories(mroot / ".nexus/harness/claude/emma/.config/claude");
        fs::create_directories(mroot / ".nexus/server/harness/claude/acct1");
        fs::create_directories(mroot / ".nexus/server/harness/claude/other");
        fs::create_directories(mroot / ".nexus/server/harness/claude/rowan");
        fs::create_directories(mroot / ".nexus/server/harness/claude/stella");
        fs::create_directories(mroot / ".nexus/server/harness/claude/claude");
        fs::create_directories(mroot / ".nexus/server/harness/codex/codex");
        fs::create_directories(mroot / ".nexus/server/HARNESS/claude/emma");
        fs::create_directories(mroot / ".nexus/accounts/acct1");
        fs::create_directories(mroot / ".nexus/accounts/acct2");
        fs::create_directories(mroot / ".nexus/server/accounts/acct1");
        fs::create_directories(mroot / ".nexus/server/builds/v2");
        fs::create_directories(mroot / ".nexus/server/keys");

        HostCapabilities mac;
        mac.os = TargetOS::macos;
        mac.arch = CpuArch::arm64;

        HostCapabilities lin;
        lin.os = TargetOS::linux_os;
        lin.arch = CpuArch::x86_64;
        lin.landlock_available = true;
        lin.landlock_abi = 6;
        lin.seccomp_available = true;

        auto make_base_spec = [&]() {
            WallPolicySpec s;
            s.role = SeatRole::ai;
            s.seat_name = "emma";
            s.login_home = mroot.string();
            s.ai_home = (mroot / "home").string();
            s.tmp_dir = (mroot / "tmp").string();
            s.cwd = (mroot / "home").string();
            s.own_harness_home = (mroot / ".nexus/server/harness/claude/emma").string();
            s.net_deny = true;
            s.preflight_command = false;
            s.argv = {"/bin/sh"};
            return s;
        };

        auto has_refusal = [](const std::vector<Refusal>& rs, const char* code) {
            for (const auto& r : rs) {
                if (r.code == code) return true;
            }
            return false;
        };

        // 1) harness/<driver>/<seat> and builds/<child> read grants succeed on both macOS and Linux,
        //    while builds/<child> write grants are refused (builds carve-out is strictly read-only).
        {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {
                (mroot / ".nexus/server/harness/claude/emma").string(),
                (mroot / ".nexus/server/builds/v2").string(),
            };
            const WallPlan pm = build_plan(s, mac);
            CHECK(pm.ok());
            const WallPlan pl = build_plan(s, lin);
            CHECK(pl.ok());
            const std::size_t first_deny_pos = pm.darwin.profile_text.find(
                "(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY");
            const std::size_t last_allow_pos = pm.darwin.profile_text.rfind("(allow file-read* (subpath (param \"READ");
            const std::size_t last_deny_pos = pm.darwin.profile_text.rfind(
                "(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY");
            CHECK(first_deny_pos != std::string::npos);
            CHECK(last_allow_pos != std::string::npos);
            CHECK(last_deny_pos != std::string::npos);
            CHECK(first_deny_pos < last_allow_pos);
            CHECK(last_allow_pos < last_deny_pos);

            WallPolicySpec s_bw = make_base_spec();
            s_bw.extra_write_dirs = {(mroot / ".nexus/server/builds/v2").string()};
            const WallPlan pm_bw = build_plan(s_bw, mac);
            CHECK(!pm_bw.ok() && has_refusal(pm_bw.refusals, "grant_inside_deny"));
            const WallPlan pl_bw = build_plan(s_bw, lin);
            CHECK(!pl_bw.ok() && has_refusal(pl_bw.refusals, "grant_inside_deny"));
        }

        // 2) Bare harness/, 1-component harness/<driver>, keys, accounts/*, and builds root are refused.
        for (const std::string& bad : {
                 (mroot / ".nexus/server/harness").string(),
                 (mroot / ".nexus/server/harness/claude").string(),
                 (mroot / ".nexus/server/accounts").string(),
                 (mroot / ".nexus/accounts/acct1").string(),
                 (mroot / ".nexus/server/keys").string(),
                 (mroot / ".nexus/server/builds").string(),
                 (mroot / ".nexus/server/work/emma").string(),
                 (mroot / ".nexus/server/tmp/emma").string(),
                 (mroot / ".nexus/server/mcp/emma").string(),
             }) {
            fs::create_directories(bad);
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {bad};
            CHECK(!build_plan(s, mac).ok());
            CHECK(!build_plan(s, lin).ok());
        }

        // 3) Nested caller deny inside a grant is refused on BOTH macOS and Linux.
        {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/emma").string()};
            s.deny_dirs = {(mroot / ".nexus/server/harness/claude/emma/other").string()};
            const WallPlan pm = build_plan(s, mac);
            CHECK(!pm.ok() && has_refusal(pm.refusals, "deny_inside"));
            const WallPlan pl = build_plan(s, lin);
            CHECK(!pl.ok() && has_refusal(pl.refusals, "deny_inside"));
        }

        // 4) Uppercase HARNESS/<driver>/<seat> is refused on Linux (case-sensitive carve-out).
        {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {(mroot / ".nexus/server/HARNESS/claude/emma").string()};
            const WallPlan pl = build_plan(s, lin);
            CHECK(!pl.ok() && has_refusal(pl.refusals, "grant_inside_deny"));
        }

        // 5) Explicit caller deny of ~/.nexus/server overrides the carve-out.
        {
            WallPolicySpec s = make_base_spec();
            s.deny_dirs = {(mroot / ".nexus/server").string()};
            s.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/emma").string()};
            const WallPlan pm = build_plan(s, mac);
            CHECK(!pm.ok() && has_refusal(pm.refusals, "grant_inside_deny"));
        }

        // 6) Cross-seat harness, account-named harness/<driver>/<acct>, and empty own_harness_home are refused.
        {
            for (const fs::path& bad_harn : {mroot / ".nexus/server/harness/claude/other",
                                             mroot / ".nexus/server/harness/claude/acct1"}) {
                WallPolicySpec s = make_base_spec();
                s.extra_read_dirs = {bad_harn.string()};
                CHECK(!build_plan(s, mac).ok());
                CHECK(!build_plan(s, lin).ok());
            }

            WallPolicySpec s_empty = make_base_spec();
            s_empty.own_harness_home.clear();
            s_empty.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/emma").string()};
            CHECK(!build_plan(s_empty, mac).ok());
            CHECK(!build_plan(s_empty, lin).ok());
        }

        // 7) Per-seat isolation (rowan vs stella) and unnamed seat==driver (claude/claude, codex/codex).
        {
            WallPolicySpec rowan = make_base_spec();
            rowan.seat_name = "rowan";
            rowan.own_harness_home = (mroot / ".nexus/server/harness/claude/rowan").string();
            rowan.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/rowan").string()};
            CHECK(build_plan(rowan, mac).ok());
            CHECK(build_plan(rowan, lin).ok());

            rowan.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/stella").string()};
            CHECK(!build_plan(rowan, mac).ok());
            CHECK(!build_plan(rowan, lin).ok());

            for (const char* u : {"claude", "codex"}) {
                WallPolicySpec unnamed = make_base_spec();
                unnamed.seat_name = u;
                unnamed.own_harness_home = (mroot / ".nexus/server/harness" / u / u).string();
                unnamed.extra_read_dirs = {unnamed.own_harness_home};
                CHECK(build_plan(unnamed, mac).ok());
                CHECK(build_plan(unnamed, lin).ok());
            }
        }

        // 8) own_account_home RW grant under per-seat ~/.nexus/{,server/}harness/<drv>/<seat>:
        //    succeeds for own seat, refuses all shared accounts/* and cross-seat/account harness paths,
        //    refuses login_home and forbidden login_home subtrees, refuses nested .ssh inside own_account_home,
        //    emits Seatbelt file-write-unlink + ACCTDENY on macOS, and keeps $HOME + $HOME/.config read-only
        //    under Landlock on Linux while granting handled_fs only to fixed safe harness subdirs.
        {
            for (const fs::path& valid_oa : {mroot / ".nexus/server/harness/claude/emma", mroot / ".nexus-v2/harness/claude/emma",
                                             mroot / ".nexus/harness/claude/emma"}) {
                std::error_code ec;
                fs::create_directories(valid_oa / "Library/Caches", ec);
                fs::create_directories(valid_oa / "Library/Application Support", ec);
                fs::create_directories(valid_oa / "Library/Preferences", ec);
                fs::create_directories(valid_oa / "Library/Logs", ec);
                WallPolicySpec s = make_base_spec();
                s.own_harness_home.clear();
                s.own_account_home = valid_oa.string();
                s.extra_write_dirs = {s.own_account_home};
                const WallPlan pm = build_plan(s, mac);
                CHECK(pm.ok());
                const WallPlan pl = build_plan(s, lin);
                CHECK(pl.ok());

                const std::string c_oa = fs::weakly_canonical(valid_oa).generic_string();
                std::string home_write_param;
                bool saw_hs_tmp = false;
                bool saw_hs_claude = false;
                bool saw_hs_cfg_claude = false;
                bool saw_hs_cfg_root = false;
                bool saw_hs_lib_caches = false;
                bool saw_hs_lib_appsup = false;
                bool saw_hs_lib_root = false;
                for (const std::string& kv : pm.darwin.params) {
                    if (kv.rfind("WRITE", 0) == 0) {
                        const std::size_t eq = kv.find('=');
                        if (eq != std::string::npos && kv.substr(eq + 1) == c_oa) {
                            home_write_param = kv.substr(0, eq);
                        }
                    } else if (kv.rfind("HOMESUB", 0) == 0) {
                        const std::size_t eq = kv.find('=');
                        if (eq == std::string::npos) continue;
                        const std::string hname = kv.substr(0, eq);
                        const std::string hval = kv.substr(eq + 1);
                        if (hval == c_oa + "/tmp") saw_hs_tmp = true;
                        if (hval == c_oa + "/.claude") saw_hs_claude = true;
                        if (hval == c_oa + "/.config/claude") saw_hs_cfg_claude = true;
                        if (hval == c_oa + "/.config") saw_hs_cfg_root = true;
                        if (hval == c_oa + "/Library/Caches") saw_hs_lib_caches = true;
                        if (hval == c_oa + "/Library/Application Support") saw_hs_lib_appsup = true;
                        if (hval == c_oa + "/Library") saw_hs_lib_root = true;
                        CHECK(pm.darwin.profile_text.find(
                                  "(allow file-read* file-write* (subpath (param \"" + hname + "\")))") !=
                              std::string::npos);
                        CHECK(pm.darwin.profile_text.find(
                                  "(deny file-write-unlink (literal (param \"" + hname + "\")))") !=
                              std::string::npos);
                    }
                }
                CHECK(!home_write_param.empty());
                // macOS Seatbelt matches Linux: driver home root is read-only (NEVER file-write*),
                // .config root has no write grant, and only pre-created vendor subdirs get HOMESUB file-write*!
                CHECK(pm.darwin.profile_text.find(
                          "(allow file-read* (subpath (param \"" + home_write_param + "\")))") !=
                      std::string::npos);
                CHECK(pm.darwin.profile_text.find(
                          "(allow file-read* file-write* (subpath (param \"" + home_write_param + "\")))") ==
                      std::string::npos);
                CHECK(saw_hs_tmp && saw_hs_claude && saw_hs_cfg_claude && !saw_hs_cfg_root && saw_hs_lib_caches && saw_hs_lib_appsup && !saw_hs_lib_root);

                const std::size_t hs_w =
                    pm.darwin.profile_text.rfind("(allow file-read* file-write* (subpath (param \"HOMESUB");
                const std::size_t unlink_d =
                    pm.darwin.profile_text.rfind("(deny file-write-unlink (literal (param \"HOMESUB");
                const std::size_t acct_d = pm.darwin.profile_text.rfind("ACCTDENY");
                CHECK(hs_w != std::string::npos && unlink_d != std::string::npos && acct_d != std::string::npos);
                CHECK(hs_w < unlink_d);
                CHECK(unlink_d < acct_d);

                if (valid_oa == mroot / ".nexus/server/harness/claude/emma") {
                    bool saw_ro_root = false;
                    bool saw_rw_root = false;
                    bool saw_rw_claude = false;
                    bool saw_rw_cfg_claude = false;
                    bool saw_rw_cfg_root = false;
                    for (const auto& rule : pl.linux_plan.rules) {
                        if (rule.path == c_oa) {
                            if (rule.access == pl.linux_plan.handled_fs) saw_rw_root = true;
                            else saw_ro_root = true;
                        } else if (rule.path == c_oa + "/.claude" && rule.access == pl.linux_plan.handled_fs) {
                            saw_rw_claude = true;
                        } else if (rule.path == c_oa + "/.config/claude" && rule.access == pl.linux_plan.handled_fs) {
                            saw_rw_cfg_claude = true;
                        } else if (rule.path == c_oa + "/.config" && rule.access == pl.linux_plan.handled_fs) {
                            saw_rw_cfg_root = true;
                        }
                    }
                    CHECK(saw_ro_root && !saw_rw_root);
                    CHECK(saw_rw_claude && saw_rw_cfg_claude && !saw_rw_cfg_root);
                }
            }

            WallPolicySpec s = make_base_spec();
            s.own_harness_home.clear();
            s.own_account_home = (mroot / ".nexus/server/harness/claude/emma").string();
            s.extra_write_dirs = {s.own_account_home};

            // Shared accounts/* and sibling harness paths refused on both OSes.
            for (const fs::path& bad_rd : {mroot / ".nexus/accounts/acct1",
                                           mroot / ".nexus/accounts/acct2",
                                           mroot / ".nexus/server/accounts/acct1",
                                           mroot / ".nexus/server/harness/claude/stella"}) {
                WallPolicySpec s_sib = s;
                s_sib.extra_read_dirs = {bad_rd.string()};
                CHECK(!build_plan(s_sib, mac).ok());
                CHECK(!build_plan(s_sib, lin).ok());
            }

            // own_account_home == login_home, shared ~/.nexus/accounts/*, v1 ~/.nexus/server/accounts/*,
            // account-named harness/<drv>/<acct>, or forbidden login_home/server paths refused.
            for (const fs::path& bad_oa : {mroot,
                                           mroot / "Library/LaunchAgents",
                                           mroot / ".aws",
                                           mroot / ".gnupg",
                                           mroot / ".nexus/accounts/acct1",
                                           mroot / ".nexus/server/accounts/acct1",
                                           mroot / ".nexus/server/harness/claude/acct1",
                                           mroot / ".nexus/server/store"}) {
                fs::create_directories(bad_oa);
                WallPolicySpec s_lh = make_base_spec();
                s_lh.own_harness_home.clear();
                s_lh.own_account_home = bad_oa.string();
                s_lh.extra_write_dirs = {bad_oa.string()};
                const WallPlan pm_lh = build_plan(s_lh, mac);
                CHECK(!pm_lh.ok() && has_refusal(pm_lh.refusals, "bad_account_home"));
                const WallPlan pl_lh = build_plan(s_lh, lin);
                CHECK(!pl_lh.ok() && has_refusal(pl_lh.refusals, "bad_account_home"));
            }

            // Nested .ssh inside own_account_home refused closed on both OSes.
            fs::create_directories(mroot / ".nexus/server/harness/claude/emma/.ssh");
            const WallPlan pm_sec = build_plan(s, mac);
            CHECK(!pm_sec.ok() && has_refusal(pm_sec.refusals, "account_home_contains_secrets"));
            const WallPlan pl_sec = build_plan(s, lin);
            CHECK(!pl_sec.ok() && has_refusal(pl_sec.refusals, "account_home_contains_secrets"));
            fs::remove_all(mroot / ".nexus/server/harness/claude/emma/.ssh");

            // F3: Read-only driver binary carve-outs under ~/.nexus/server/{harness-binaries,current/drivers,
            // releases/<rel>/drivers,drivers} + multi-hop symlink ~/.local/bin/muse -> ~/.nexus/server/current/drivers/muse/bin/muse.
            const fs::path hbins = mroot / ".nexus/server/harness-binaries";
            const fs::path rel_muse_bin = mroot / ".nexus/server/releases/1.0.80/drivers/muse/bin";
            const fs::path direct_drv = mroot / ".nexus/server/drivers/muse";
            const fs::path local_bin = mroot / ".local/bin";
            fs::create_directories(hbins);
            fs::create_directories(rel_muse_bin);
            fs::create_directories(direct_drv);
            fs::create_directories(local_bin);
            for (const fs::path& exe_p : {hbins / "codex-0.153.4", rel_muse_bin / "muse"}) {
                std::FILE* fp = std::fopen(exe_p.c_str(), "wb");
                CHECK(fp != nullptr);
                if (fp != nullptr) {
                    const char body[] = "#!/bin/sh\nexit 0\n";
                    (void)std::fwrite(body, 1, sizeof(body) - 1, fp);
                    std::fclose(fp);
                }
                ::chmod(exe_p.c_str(), 0755);
            }
            fs::create_directory_symlink("releases/1.0.80", mroot / ".nexus/server/current");
            fs::create_symlink(mroot / ".nexus/server/current/drivers/muse/bin/muse", local_bin / "muse");

            for (const fs::path& ok_ro : {hbins,
                                          mroot / ".nexus/server/current/drivers/muse",
                                          mroot / ".nexus/server/releases/1.0.80/drivers/muse",
                                          direct_drv}) {
                WallPolicySpec s_ro = make_base_spec();
                s_ro.extra_read_dirs = {ok_ro.string()};
                const WallPlan pm_ro = build_plan(s_ro, mac);
                const WallPlan pl_ro = build_plan(s_ro, lin);
                CHECK(pm_ro.ok());
                CHECK(pl_ro.ok());

                // Write grants to read-only binary carve-outs must be refused!
                WallPolicySpec s_bad_w = make_base_spec();
                s_bad_w.extra_write_dirs = {ok_ro.string()};
                CHECK(!build_plan(s_bad_w, mac).ok());
                CHECK(!build_plan(s_bad_w, lin).ok());
            }

            // Multi-hop symlink argv[0] (~/.local/bin/muse -> ~/.nexus/server/current/drivers/muse/bin/muse):
            // Seatbelt must re-emit metadata on .nexus/server ancestors, file-read* on .nexus/server/current,
            // and process-exec* on READ after the implicit .nexus/server deny!
            {
                WallPolicySpec s_sym = make_base_spec();
                s_sym.argv = {(local_bin / "muse").string()};
                s_sym.extra_read_dirs = {(mroot / ".nexus/server/releases/1.0.80/drivers/muse").string()};
                const WallPlan pm_sym = build_plan(s_sym, mac);
                const WallPlan pl_sym = build_plan(s_sym, lin);
                CHECK(pm_sym.ok());
                CHECK(pl_sym.ok());
                CHECK(pm_sym.darwin.profile_text.find("(allow process-fork)\n") != std::string::npos);
                CHECK(pm_sym.darwin.profile_text.find("(allow process-exec* process-fork)") == std::string::npos);
                const auto deny_pos = pm_sym.darwin.profile_text.find("(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY");
                const auto exec_reallow_pos = pm_sym.darwin.profile_text.rfind("(allow process-exec* (subpath (param \"READ");
                const auto cur_link_pos = pm_sym.darwin.profile_text.rfind(".nexus/server/current\"))");
                CHECK(deny_pos != std::string::npos);
                CHECK(exec_reallow_pos != std::string::npos && exec_reallow_pos > deny_pos);
                CHECK(cur_link_pos != std::string::npos && cur_link_pos > deny_pos);
            }

            // The seat's own memory lies inside ~/.nexus/server, which the command preflight protects: a command there,
            // or naming it, passes, as the wall lets it; another seat's memory, and the server's keys, do not.
            for (const HostCapabilities& os : {mac, lin}) {
                const fs::path mem = mroot / ".nexus/server/ais/emma/memory";
                fs::create_directories(mem);
                fs::create_directories(mroot / ".nexus/server/ais/stella/memory");
                WallPolicySpec s_m = make_base_spec();
                s_m.extra_write_dirs = {mem.string()};
                s_m.preflight_command = true;
                s_m.cwd = mem.string();
                s_m.argv = {"/bin/ls", mem.string()};
                CHECK(build_plan(s_m, os).ok());
                WallPolicySpec s_ro = s_m;  // granted to read only: the same
                s_ro.extra_write_dirs.clear();
                s_ro.extra_read_dirs = {mem.string()};
                CHECK(build_plan(s_ro, os).ok());
                for (const fs::path& not_ours : {mroot / ".nexus/server/ais/stella/memory", mroot / ".nexus/server/keys",
                                                 mroot / ".nexus/server"}) {
                    s_m.argv = {"/bin/ls", not_ours.string()};
                    CHECK(has_refusal(build_plan(s_m, os).refusals, "root_walk_refused"));
                }
            }

            // A granted builds/<child> is read and run, never written (as on Linux, and as v1): a helper or a harness of
            // the running build lives there. It cannot be an exec_file.
            {
                const fs::path bdir = mroot / ".nexus/server/builds/v2";
                fs::create_directories(bdir);
                const fs::path bfile = bdir / "artefact";
                {
                    FILE* fp = std::fopen(bfile.c_str(), "wb");
                    CHECK(fp != nullptr);
                    if (fp != nullptr) {
                        std::fwrite("#!/bin/sh\n", 1, 10, fp);
                        std::fclose(fp);
                    }
                    ::chmod(bfile.c_str(), 0755);
                }
                WallPolicySpec s_b = make_base_spec();
                s_b.extra_read_dirs = {bdir.string()};
                const WallPlan pm_b = build_plan(s_b, mac);
                CHECK(pm_b.ok());
                CHECK(pm_b.darwin.profile_text.find("(allow file-read* (subpath (param \"READ0\")))") != std::string::npos);
                CHECK(pm_b.darwin.profile_text.find("(allow process-exec* (subpath (param \"READ0\")))") != std::string::npos);
                CHECK(pm_b.darwin.profile_text.rfind("(allow process-exec* (subpath (param \"READ0\")))") >
                      pm_b.darwin.profile_text.find("(deny file-read* file-write* process-exec* network-outbound"));
                CHECK(pm_b.darwin.profile_text.find("file-write* (subpath (param \"READ0\")") == std::string::npos);

                WallPolicySpec s_bef = make_base_spec();
                s_bef.extra_exec_files = {bfile.string()};
                CHECK(!build_plan(s_bef, mac).ok());
                CHECK(!build_plan(s_bef, lin).ok());
            }

            // F3 single-file EXECFILE: ~/.local/bin/muse-standalone produces EXECFILE0 literal and NO READ dir for ~/.local/bin;
            // ~/.nexus/server/harness-binaries/codex also re-emits EXECFILE0 after the implicit .nexus/server DENY!
            {
                const fs::path local_muse = local_bin / "muse-standalone";
                {
                    FILE* fp = std::fopen(local_muse.c_str(), "wb");
                    CHECK(fp != nullptr);
                    if (fp != nullptr) {
                        std::fwrite("#!/bin/sh\nexit 0\n", 1, 17, fp);
                        std::fclose(fp);
                    }
                    ::chmod(local_muse.c_str(), 0755);
                }
                WallPolicySpec s_ef = make_base_spec();
                s_ef.argv = {local_muse.string()};
                s_ef.extra_exec_files = {local_muse.string()};
                const WallPlan pm_ef = build_plan(s_ef, mac);
                const WallPlan pl_ef = build_plan(s_ef, lin);
                CHECK(pm_ef.ok());
                CHECK(pl_ef.ok());
                CHECK(std::find(pm_ef.read_dirs.begin(), pm_ef.read_dirs.end(), local_bin.string()) ==
                      pm_ef.read_dirs.end());
                CHECK(pm_ef.exec_files.size() == 1);
                CHECK(pm_ef.darwin.profile_text.find("(allow process-fork)\n") != std::string::npos);
                CHECK(pm_ef.darwin.profile_text.find("(allow process-exec* process-fork)") == std::string::npos);
                CHECK(pm_ef.darwin.profile_text.find("(allow file-read* process-exec* (literal (param \"EXECFILE0\")))") !=
                      std::string::npos);
                for (const std::string& dp : pm_ef.darwin.params) {
                    CHECK(dp.rfind("READ", 0) != 0 || dp.find(local_bin.string()) == std::string::npos);
                }

                const fs::path hbin_cx = hbins / "codex-bin";
                {
                    FILE* fp = std::fopen(hbin_cx.c_str(), "wb");
                    CHECK(fp != nullptr);
                    if (fp != nullptr) {
                        std::fwrite("#!/bin/sh\nexit 0\n", 1, 17, fp);
                        std::fclose(fp);
                    }
                    ::chmod(hbin_cx.c_str(), 0755);
                }
                WallPolicySpec s_hb = make_base_spec();
                s_hb.argv = {hbin_cx.string()};
                s_hb.extra_exec_files = {hbin_cx.string()};
                const WallPlan pm_hb = build_plan(s_hb, mac);
                CHECK(pm_hb.ok());
                const auto hb_deny_pos = pm_hb.darwin.profile_text.find(
                    "(deny file-read* file-write* process-exec* network-outbound (subpath (param \"DENY");
                const auto hb_ef_reallow = pm_hb.darwin.profile_text.rfind(
                    "(allow file-read* process-exec* (literal (param \"EXECFILE0\")))");
                CHECK(hb_deny_pos != std::string::npos && hb_ef_reallow != std::string::npos && hb_ef_reallow > hb_deny_pos);

                // Directory passed as extra_exec_files is refused:
                WallPolicySpec s_dir_ef = make_base_spec();
                s_dir_ef.extra_exec_files = {local_bin.string()};
                CHECK(!build_plan(s_dir_ef, mac).ok());
                CHECK(!build_plan(s_dir_ef, lin).ok());
            }

            // Forbidden .nexus/server roots & sibling subtrees remain refused even for read!
            for (const fs::path& bad_srv : {mroot / ".nexus/server",
                                            mroot / ".nexus/server/releases",
                                            mroot / ".nexus/server/releases/1.0.80",
                                            mroot / ".nexus/server/releases/1.0.80/secrets",
                                            mroot / ".nexus/server/releases/1.0.80/bin",
                                            mroot / ".nexus/server/current",
                                            mroot / ".nexus/server/drivers",
                                            mroot / ".nexus/server/secrets",
                                            mroot / ".nexus/server/tmp/emma",
                                            mroot / ".nexus/server/work/emma"}) {
                std::error_code bec;
                if (!fs::exists(bad_srv, bec)) fs::create_directories(bad_srv, bec);
                WallPolicySpec s_bad_r = make_base_spec();
                s_bad_r.extra_read_dirs = {bad_srv.string()};
                std::vector<std::string> fl_drop;
                (void)wall_floor({bad_srv.string()}, s_bad_r.ai_home, s_bad_r.login_home, {}, &fl_drop);
                CHECK(!fl_drop.empty());
                CHECK(!build_plan(s_bad_r, mac).ok());
                CHECK(!build_plan(s_bad_r, lin).ok());
            }

            // Item 5(a): Another AI's harness home (<lh>/.nexus/server/harness/claude/other and
            // <lh>/.nexus/harness/claude/other) is refused for both read and write grants!
            for (const fs::path& other_harn : {mroot / ".nexus/server/harness/claude/other",
                                               mroot / ".nexus/harness/claude/other"}) {
                std::error_code oec;
                fs::create_directories(other_harn, oec);
                WallPolicySpec s_or = make_base_spec();
                s_or.extra_read_dirs = {other_harn.string()};
                CHECK(!build_plan(s_or, mac).ok());
                CHECK(!build_plan(s_or, lin).ok());

                WallPolicySpec s_ow = make_base_spec();
                s_ow.extra_write_dirs = {other_harn.string()};
                CHECK(!build_plan(s_ow, mac).ok());
                CHECK(!build_plan(s_ow, lin).ok());
            }

            // The same in another server's state under the home, and in the running server's own, wherever it is: another
            // AI's places are not granted, nor its programs to write; this AI's own are.
            for (const fs::path& state : {mroot / ".nexus-v2", mroot / "elsewhere/state"}) {
                const auto planned = [&](const char* in, bool write) {
                    std::error_code dec;
                    fs::create_directories(state / in, dec);
                    WallPolicySpec s = make_base_spec();
                    s.state_dir = (mroot / "elsewhere/state").string();
                    s.own_harness_home = (state / "harness/claude/emma").string();
                    (write ? s.extra_write_dirs : s.extra_read_dirs) = std::vector<std::string>{(state / in).string()};
                    return build_plan(s, mac).ok() && build_plan(s, lin).ok();
                };
                fs::create_directories(state / "harness/claude/emma");
                for (const char* in : {"harness/claude/other", "harness/codex/other", "harness-accounts/claude/other/two",
                                       "harness-accounts/claude/emma/not-named", "work/other", "tmp/other", "mcp/other",
                                       "ais/other/memory", "accounts/shared"}) {
                    for (const bool write : {false, true}) {
                        const bool ok = planned(in, write);
                        if (ok) std::fprintf(stderr, "own directories: a plan grants %s\n", (state / in).c_str());
                        CHECK(!ok);
                    }
                }
                for (const char* in : {"builds/one", "harness-binaries/x", "drivers/x"}) {
                    const bool ok = planned(in, true);
                    if (ok) std::fprintf(stderr, "own directories: a plan lets %s be written\n", (state / in).c_str());
                    CHECK(!ok && planned(in, false));
                }
                for (const char* in : {"harness/claude/emma", "work/emma", "tmp/emma", "ais/emma/memory"}) CHECK(planned(in, true));
                // The home of a further account of this AI's, when it is the one the start names; never another AI's.
                for (const char* ai : {"emma", "other"}) {
                    const fs::path account = state / "harness-accounts/claude" / ai / "two";
                    fs::create_directories(account);
                    WallPolicySpec s = make_base_spec();
                    s.state_dir = (mroot / "elsewhere/state").string();
                    s.own_harness_home = s.own_account_home = account.string();
                    s.extra_write_dirs = {account.string()};
                    const bool ok = build_plan(s, mac).ok() && build_plan(s, lin).ok();
                    if (ok != (std::string(ai) == "emma")) std::fprintf(stderr, "own directories: %s: %d\n", account.c_str(), ok);
                    CHECK(ok == (std::string(ai) == "emma"));
                }
            }
            for (const char* wrap : {".nexus-v2-vault-wrap", "elsewhere/state-vault-wrap"}) {
                fs::create_directories(mroot / wrap);
                WallPolicySpec s = make_base_spec();
                s.state_dir = (mroot / "elsewhere/state").string();
                s.extra_read_dirs = {(mroot / wrap).string()};
                CHECK(!build_plan(s, mac).ok() && !build_plan(s, lin).ok());
                s.extra_read_dirs.clear();
                s.own_account_home = (mroot / wrap / "x").string();
                CHECK(!build_plan(s, mac).ok() && !build_plan(s, lin).ok());
            }
        }

        // Item 1: OS symlinked parent prefix on login_home (reproducing macOS /var/folders/... -> /private/var/folders/...)
        // with canonicalized own_harness_home / own_account_home and unresolved extra_read_dirs + Library/* subdirs.
        {
            const fs::path real_pvar = mroot / "real_private_var";
            const fs::path sym_var = mroot / "sym_var";
            const fs::path sym_lh = sym_var / "Users/pat";
            const fs::path sym_rowan = sym_lh / ".nexus/server/harness/claude/rowan";
            const fs::path sym_stella = sym_lh / ".nexus/server/harness/claude/stella";
            const fs::path sym_work = sym_lh / ".nexus/work/rowan";
            const fs::path sym_tmp = sym_lh / ".nexus/tmp/rowan";
            fs::create_directories(real_pvar / "Users/pat/.nexus/server/harness/claude/rowan");
            fs::create_directories(real_pvar / "Users/pat/.nexus/work/rowan");
            fs::create_directories(real_pvar / "Users/pat/.nexus/tmp/rowan");
            for (const char* lsub : {"Caches", "Application Support", "Preferences", "Logs"}) {
                fs::create_directories(real_pvar / "Users/pat/.nexus/server/harness/claude/rowan/Library" / lsub);
            }
            fs::create_directory_symlink("real_private_var", sym_var);

            WallPolicySpec s_var;
            s_var.role = SeatRole::ai;
            s_var.seat_name = "rowan";
            s_var.login_home = sym_lh.string(); // unresolved /sym_var/...
            s_var.ai_home = fs::canonical(sym_work).string();
            s_var.tmp_dir = fs::canonical(sym_tmp).string();
            s_var.cwd = fs::canonical(sym_work).string();
            s_var.own_harness_home = fs::canonical(sym_rowan).string(); // canonical /real_private_var/...
            s_var.own_account_home = fs::canonical(sym_rowan).string(); // canonical /real_private_var/...
            s_var.extra_write_dirs = {fs::canonical(sym_rowan).string()};
            s_var.extra_read_dirs = {sym_rowan.string()}; // unresolved /sym_var/... (lines 1941 & 1979 on macOS!)
            s_var.net_deny = true;
            s_var.preflight_command = false;
            s_var.argv = {"/bin/sh"};

            const WallPlan pm_var = build_plan(s_var, mac);
            const WallPlan pl_var = build_plan(s_var, lin);
            CHECK(pm_var.ok());
            CHECK(pl_var.ok());
            // Verify all 4 Library/* writable subdirs are emitted as HOMESUB entries on TargetOS::macos!
            int lib_subs_found = 0;
            for (const std::string& kv : pm_var.darwin.params) {
                if (kv.rfind("HOMESUB", 0) == 0 && kv.find("/Library/") != std::string::npos) {
                    ++lib_subs_found;
                }
            }
            CHECK(lib_subs_found == 4);

            // Symlink inside harness/claude/stella -> rowan MUST still be refused!
            fs::create_directory_symlink("rowan", sym_stella);
            WallPolicySpec s_evil = s_var;
            s_evil.extra_read_dirs = {sym_stella.string()};
            CHECK(!build_plan(s_evil, mac).ok());
            CHECK(!build_plan(s_evil, lin).ok());
        }

        fs::remove_all(mroot);
    }
#endif

    // The macOS renderer grants only self-targeted process information, as v1's driver walls did.
    {
        const std::string ai_home = base + "/darwin_proc_self/seat";
        const std::string tmp_dir = base + "/darwin_proc_self/tmp";
        fs::create_directories(ai_home);
        fs::create_directories(tmp_dir);
        HostCapabilities mac;
        mac.os = TargetOS::macos;
        mac.arch = CpuArch::arm64;
        mac.sandbox_exec_available = true;
        WallPolicySpec spec;
        spec.role = SeatRole::ai;
        spec.login_home = base + "/darwin_proc_self";
        spec.ai_home = ai_home;
        spec.tmp_dir = tmp_dir;
        spec.cwd = ai_home;
        spec.preflight_command = false;
        const WallPlan plan = build_plan(spec, mac);
        CHECK(plan.ok());
        const std::string& profile = plan.darwin.profile_text;
        const auto self_rule = profile.find("(allow process-info* (target self))\n");
        CHECK(self_rule != std::string::npos);
        CHECK(profile.find("process-info") == self_rule + std::strlen("(allow "));
        CHECK(profile.rfind("process-info") == profile.find("process-info"));
        CHECK(profile.find("(deny default (with no-report))\n") != std::string::npos);
    }

    return wall_check::finish("app_wall_test");
}
