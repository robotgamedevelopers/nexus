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
#include <mach-o/dyld.h>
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
                          login_home + "/Music", login_home + "/.nexus/server/keys"}) {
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
    CHECK(dropped.size() == 12);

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
        // ABI 2 + net_deny=true with empty ports works via seccomp; net_deny=false + no_ssh fails ssh_unenforceable!
        CHECK(build_plan(s, abi2).ok());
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

int main(int argc, char** argv) {
    int probe = probe_child_main(argc, argv);
    if (probe >= 0) return probe;

    const std::string base = fs::absolute("wall_test_root").generic_string();
    fs::remove_all(base);
    fs::create_directories(base);

    test_wall_floor_and_command_preflight(base);
    test_secret_guard_and_policy_refusals(base);
    test_egress_ports_and_deny_write_plans(base);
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
    fs::remove_all(live_base);
    {
        std::string smuggled = "/Users/glenn/NexusWorkspaces/emma/ok";
        smuggled.push_back('\0');
        smuggled += "/../../../../etc/passwd";
        CHECK(!check_command_line("cat " + smuggled, "/Users/glenn/NexusWorkspaces/emma",
                                  "/Users/glenn/NexusWorkspaces/emma", "/Users/glenn").ok);
        CHECK(!check_exec_argv({"/bin/cat", smuggled}, "/Users/glenn/NexusWorkspaces/emma",
                               "/Users/glenn/NexusWorkspaces/emma", "/Users/glenn").ok);
    }
    // F1 + F2 + F3 Slice 2 audit regression suite:
    // - <ai_home>/docs symlink -> ~/Documents rejected by wallFloor & build_plan
    // - /Users/glenn/.SSH and Unicode/APFS case-folded variants rejected
    // - grant-inside-deny rejected on Linux Landlock AND macOS
    // - inherited FDs > 1024 closed across full RLIMIT_NOFILE range while --dial-fd stays open
    {
        const std::string f_base = base + "/slice2_f1_f3";
        const std::string login_h = f_base + "/Users/glenn";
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

        // macOS APFS case-folded deny check (/Users/glenn/.SSH vs ~/.ssh) + symlink canonicalization:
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
        lin_host.landlock_abi = 3;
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

        const fs::path wroot = fs::temp_directory_path() / "nexus_wall_sigpipe_test";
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

#if !defined(_WIN32)
    // fable-whole.md M13: wall_floor allows ~/.nexus/server/harness/<driver>/<account> and
    // ~/.nexus/server/builds/<child>; build_plan must admit those grants without letting a
    // carve-out override a nested caller deny, must reject bare harness/ or harness/<driver>,
    // and must keep the carve-out case-sensitive on Linux.
    {
        const fs::path mroot = fs::temp_directory_path() / "nexus_wall_m13_test";
        fs::remove_all(mroot);
        fs::create_directories(mroot / "home");
        fs::create_directories(mroot / "tmp");
        fs::create_directories(mroot / ".nexus/server/harness/claude/acct1/other");
        fs::create_directories(mroot / ".nexus/server/harness/claude/other");
        fs::create_directories(mroot / ".nexus/server/harness/claude/rowan");
        fs::create_directories(mroot / ".nexus/server/harness/claude/stella");
        fs::create_directories(mroot / ".nexus/server/harness/claude/claude");
        fs::create_directories(mroot / ".nexus/server/harness/codex/codex");
        fs::create_directories(mroot / ".nexus/server/HARNESS/claude/acct1");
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
            s.own_harness_home = (mroot / ".nexus/server/harness/claude/acct1").string();
            s.net_deny = true;
            s.preflight_command = false;
            s.argv = {"/bin/sh"};
            return s;
        };

        // 1) harness/<driver>/<account> and builds/<child> read grants succeed on both macOS and Linux.
        {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {
                (mroot / ".nexus/server/harness/claude/acct1").string(),
                (mroot / ".nexus/server/builds/v2").string(),
            };
            const WallPlan pm = build_plan(s, mac);
            CHECK(pm.ok());
            const WallPlan pl = build_plan(s, lin);
            CHECK(pl.ok());
            // Seatbelt ordering: implicit ~/.nexus/server DENY precedes carve-out READ allow,
            // and non-implicit DENY (e.g. ~/.ssh) comes AFTER the carve-out allow.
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
        }

        // 2) Bare harness/, 1-component harness/<driver>, keys, and builds root are refused.
        for (const std::string& bad : {
                 (mroot / ".nexus/server/harness").string(),
                 (mroot / ".nexus/server/harness/claude").string(),
                 (mroot / ".nexus/server/keys").string(),
                 (mroot / ".nexus/server/builds").string(),
             }) {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {bad};
            const WallPlan pm = build_plan(s, mac);
            CHECK(!pm.ok());
            const WallPlan pl = build_plan(s, lin);
            CHECK(!pl.ok());
        }

        // 3) Nested caller deny inside a harness carve-out is refused on BOTH macOS and Linux.
        {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/acct1").string()};
            s.deny_dirs = {(mroot / ".nexus/server/harness/claude/acct1/other").string()};
            const WallPlan pm = build_plan(s, mac);
            CHECK(!pm.ok());
            CHECK(contains_code(pm.refusals, "deny_inside"));
            const WallPlan pl = build_plan(s, lin);
            CHECK(!pl.ok());
            CHECK(contains_code(pl.refusals, "deny_inside"));
        }

        // 4) Uppercase HARNESS/<driver>/<account> is refused on Linux (case-sensitive carve-out).
        {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {(mroot / ".nexus/server/HARNESS/claude/acct1").string()};
            const WallPlan pl = build_plan(s, lin);
            CHECK(!pl.ok());
            CHECK(contains_code(pl.refusals, "grant_inside_deny"));
        }

        // 5) Explicit caller deny of ~/.nexus/server still overrides the carve-out.
        {
            WallPolicySpec s = make_base_spec();
            s.deny_dirs = {(mroot / ".nexus/server").string()};
            s.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/acct1").string()};
            const WallPlan pm = build_plan(s, mac);
            CHECK(!pm.ok());
            CHECK(contains_code(pm.refusals, "grant_inside_deny"));
        }

        // 6) Cross-seat harness read (another account under harness/claude/other) is REFUSED on both macOS and Linux.
        {
            WallPolicySpec s = make_base_spec();
            s.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/other").string()};
            const WallPlan pm = build_plan(s, mac);
            CHECK(!pm.ok());
            CHECK(contains_code(pm.refusals, "grant_inside_deny"));
            const WallPlan pl = build_plan(s, lin);
            CHECK(!pl.ok());
            CHECK(contains_code(pl.refusals, "grant_inside_deny"));
        }

        // 7) Empty own_harness_home refuses ALL harness/<driver>/<account> grants on both macOS and Linux.
        {
            WallPolicySpec s = make_base_spec();
            s.own_harness_home.clear();
            s.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/acct1").string()};
            const WallPlan pm = build_plan(s, mac);
            CHECK(!pm.ok());
            CHECK(contains_code(pm.refusals, "grant_inside_deny"));
            const WallPlan pl = build_plan(s, lin);
            CHECK(!pl.ok());
            CHECK(contains_code(pl.refusals, "grant_inside_deny"));
        }

        // 8) Two named seats (rowan, stella) sharing the same login account get distinct per-seat
        //    harness homes and cannot read each other's harness home on macOS or Linux.
        {
            WallPolicySpec rowan = make_base_spec();
            rowan.seat_name = "rowan";
            rowan.own_harness_home = (mroot / ".nexus/server/harness/claude/rowan").string();
            rowan.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/rowan").string()};
            CHECK(build_plan(rowan, mac).ok());
            CHECK(build_plan(rowan, lin).ok());

            rowan.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/stella").string()};
            const WallPlan r_mac = build_plan(rowan, mac);
            CHECK(!r_mac.ok() && contains_code(r_mac.refusals, "grant_inside_deny"));
            const WallPlan r_lin = build_plan(rowan, lin);
            CHECK(!r_lin.ok() && contains_code(r_lin.refusals, "grant_inside_deny"));
        }

        // 9) Unnamed setup (seat == driver: harness/claude/claude, harness/codex/codex) is allowed
        //    with zero seat==driver collision refusal, and remains isolated from other drivers/seats.
        {
            WallPolicySpec claude = make_base_spec();
            claude.seat_name = "claude";
            claude.own_harness_home = (mroot / ".nexus/server/harness/claude/claude").string();
            claude.extra_read_dirs = {(mroot / ".nexus/server/harness/claude/claude").string()};
            CHECK(build_plan(claude, mac).ok());
            CHECK(build_plan(claude, lin).ok());

            claude.extra_read_dirs = {(mroot / ".nexus/server/harness/codex/codex").string()};
            CHECK(!build_plan(claude, mac).ok());
            CHECK(!build_plan(claude, lin).ok());

            WallPolicySpec codex = make_base_spec();
            codex.seat_name = "codex";
            codex.own_harness_home = (mroot / ".nexus/server/harness/codex/codex").string();
            codex.extra_read_dirs = {(mroot / ".nexus/server/harness/codex/codex").string()};
            CHECK(build_plan(codex, mac).ok());
            CHECK(build_plan(codex, lin).ok());
        }

        fs::remove_all(mroot);
    }
#endif

    return wall_check::finish("app_wall_test");
}
