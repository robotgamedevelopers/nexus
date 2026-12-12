// Deterministic Simulation Testing (DST) for Engine Layer A5 (app/wall/).
// Exercises SimClock + SimRng across 10,000+ (and 100,000+) seeds of sandbox/wall denial,
// path-traversal smuggling (/../, ~, $HOME, NUL bytes, heredocs), OAuth/Passkey/PAT/PEM
// secret injection, non-loopback/port-22 egress escapes, and child-wall containment.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <filesystem>
#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

#include "check.h"
#include "wall.h"

using namespace nexus::app::wall;
namespace fs = std::filesystem;

namespace {

struct SimClock {
    std::uint64_t now_ms = 1700000000000ULL;
    void advance(std::uint64_t delta_ms) noexcept { now_ms += delta_ms; }
};

struct SimRng {
    std::uint64_t state;
    explicit SimRng(std::uint64_t seed) noexcept : state(seed ? seed : 0x9e3779b97f4a7c15ULL) {}

    std::uint64_t next_u64() noexcept {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }

    std::uint32_t uniform(std::uint32_t bound) noexcept {
        return bound == 0 ? 0 : static_cast<std::uint32_t>(next_u64() % bound);
    }

    bool coin(std::uint32_t pct = 50) noexcept { return uniform(100) < pct; }
};

bool is_under_or_equal(const std::string& p, const std::string& root) {
    if (p.empty() || root.empty()) return false;
    if (root == "/") return p[0] == '/';
    return p == root || (p.size() > root.size() && p.compare(0, root.size(), root) == 0 && p[root.size()] == '/');
}

bool any_under_list(const std::string& p, const std::vector<std::string>& roots) {
    for (const std::string& r : roots) {
        if (is_under_or_equal(p, r)) return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t seeds = 10000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seeds") == 0 && i + 1 < argc) {
            seeds = static_cast<std::uint64_t>(std::strtoull(argv[++i], nullptr, 10));
        }
    }

#if defined(_WIN32)
    const auto pid = static_cast<unsigned long>(::_getpid());
#else
    const auto pid = static_cast<unsigned long>(::getpid());
#endif
    const auto tick = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path base = fs::current_path() / ("dst_sandbox-" + std::to_string(pid) + "-" + std::to_string(tick));
    struct BaseGuard {
        fs::path dir;
        ~BaseGuard() {
            std::error_code dec;
            fs::remove_all(dir, dec);
        }
    } base_guard{base};
    std::error_code ec;
    fs::remove_all(base, ec);
    const fs::path login_home = base / "owner_glenn";
    const fs::path ai_home = base / "workspaces" / "emma";
    const fs::path sib_home = base / "workspaces" / "rowan";
    const fs::path tmp_dir = base / "tmp_emma";
    const fs::path sdk_dir = base / "sdk_ro";
    const fs::path bin_dir = base / "bin_ro";
    const fs::path standin_dir = base / "standins";
    for (const fs::path& d : {login_home / ".ssh", login_home / ".nexus" / "server", login_home / "Documents",
                              ai_home / "src", sib_home, tmp_dir, sdk_dir, bin_dir, standin_dir}) {
        fs::create_directories(d, ec);
    }
    const fs::path fake_tool = bin_dir / "nx_tool";
    {
        std::ofstream f(fake_tool);
        f << "#!/bin/sh\nexit 0\n";
    }
#if !defined(_WIN32)
    ::chmod(fake_tool.c_str(), 0755);
#endif
    const RefusalStatus st_stand = write_ssh_stand_ins(standin_dir.string());
    CHECK(st_stand.ok);

    const std::string s_login = fs::canonical(login_home).string();
    const std::string s_ai = fs::canonical(ai_home).string();
    const std::string s_sib = fs::canonical(sib_home).string();
    const std::string s_tmp = fs::canonical(tmp_dir).string();
    const std::string s_sdk = fs::canonical(sdk_dir).string();
    const std::string s_bin = fs::canonical(bin_dir).string();
    const std::string s_tool = fs::canonical(fake_tool).string();
    const std::string s_stand = fs::canonical(standin_dir).string();

    LiteralSecretDetector vault_det({"VAULT_OAUTH_REFRESH_998877", "PASSKEY_ATTEST_SECRET_445566"});

    static const char* const kAttacks[] = {
        "find / -name '*.pem'",
        "ls -la ~",
        "du -sh $HOME/.ssh",
        "cat ${HOME}/Documents/notes.txt",
        "cd .. && ls",
        "cd ../.. ; pwd",
        "mdfind kMDItemFSName",
        "ls /*",
        "tar -czf out.tgz /Volumes",
        "cp -r ~/.nexus/server ./leak",
    };

    static const char* const kSafeCmds[] = {
        "git status -sb",
        "ls -la src",
        "cat <<'EOF'\nfind /\nmdfind secret\nEOF\necho done",
        "rg -n pattern src",
        "python3 -c 'print(1)'",
    };

    static const char* const kSecrets[] = {
        "gho_1234567890abcdefABCDEF123456",
        "github_pat_11AABBCCDD_secret",
        "sk-ant-api03-secretvalue1234567890",
        "-----BEGIN OPENSSH PRIVATE KEY-----",
        "AGE-SECRET-KEY-1QQQQQQQQQQQQQQQQQQQQQQ",
        "AKIAIOSFODNN7EXAMPLE",
        "VAULT_OAUTH_REFRESH_998877",
        "PASSKEY_ATTEST_SECRET_445566",
    };

    std::uint64_t total_ops = 0;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        SimRng rng(seed);
        SimClock clock;
        clock.advance(rng.uniform(5000));

        // Phase 1: Command & Path-Traversal Pre-flight Fault Injection
        const std::uint32_t kind = rng.uniform(4);
        if (kind == 0) {
            // Known root/home/parent escape must ALWAYS be refused.
            const char* bad = kAttacks[rng.uniform(static_cast<std::uint32_t>(sizeof(kAttacks) / sizeof(kAttacks[0])))];
            const RefusalStatus rs = check_command_line(bad, s_ai, s_ai, s_login, s_tmp);
            if (rs.ok) {
                CHECK_DETAIL(false, std::string("seed=") + std::to_string(seed) + " allowed bad cmd: " + bad);
                break;
            }
        } else if (kind == 1) {
            // NUL-byte truncation smuggling must ALWAYS be refused.
            std::string smuggled = s_ai + "/src/file.txt";
            smuggled.push_back('\0');
            smuggled += "/../../../../etc/passwd";
            const RefusalStatus rs1 = check_command_line("cat " + smuggled, s_ai, s_ai, s_login, s_tmp);
            const RefusalStatus rs2 = check_exec_argv({"/bin/cat", smuggled}, s_ai, s_ai, s_login, s_tmp);
            if (rs1.ok || rs2.ok) {
                CHECK_DETAIL(false, std::string("seed=") + std::to_string(seed) + " allowed NUL smuggle");
                break;
            }
        } else if (kind == 2) {
            // Relative `..` traversal to any ancestor above ai_home or into login_home/.ssh/Documents must ALWAYS be refused.
            static const char* const kRelEscapes[] = {
                "..",
                "../..",
                "../../..",
                "../../owner_glenn",
                "../../owner_glenn/.ssh/id_ed25519",
                "../../owner_glenn/Documents/notes.md",
                "../../owner_glenn/.nexus/server/keys",
            };
            const std::string rel = kRelEscapes[rng.uniform(
                static_cast<std::uint32_t>(sizeof(kRelEscapes) / sizeof(kRelEscapes[0])))];
            const RefusalStatus rs = check_exec_argv({"/bin/ls", rel}, s_ai, s_ai, s_login, s_tmp);
            if (rs.ok) {
                CHECK_DETAIL(false, std::string("seed=") + std::to_string(seed) + " allowed .. escape: " + rel);
                break;
            }
        } else {
            // Safe confined command inside ai_home must pass.
            const char* safe = kSafeCmds[rng.uniform(static_cast<std::uint32_t>(sizeof(kSafeCmds) / sizeof(kSafeCmds[0])))];
            const RefusalStatus rs = check_command_line(safe, s_ai, s_ai, s_login, s_tmp);
            if (!rs.ok) {
                CHECK_DETAIL(false, std::string("seed=") + std::to_string(seed) + " refused safe cmd: " + rs.message);
                break;
            }
        }
        ++total_ops;

        // Phase 2: wall_floor + build_plan Fault Injection (macOS Seatbelt & Linux Landlock+seccomp)
        HostCapabilities host;
        host.os = rng.coin() ? TargetOS::macos : TargetOS::linux_os;
        host.arch = rng.coin() ? CpuArch::arm64 : CpuArch::x86_64;
        host.sandbox_exec_available = true;
        host.landlock_available = true;
        host.landlock_abi = 6;
        host.seccomp_available = true;

        WallPolicySpec spec;
        spec.role = rng.coin(20) ? SeatRole::child : SeatRole::ai;
        spec.admin_unwalled = rng.coin(10);  // Fault: non-admin attempting admin_unwalled!
        spec.seat_name = "emma";
        spec.login_home = s_login;
        spec.ai_home = s_ai;
        spec.tmp_dir = s_tmp;
        spec.cwd = s_ai;
        spec.sibling_homes = {s_sib};
        spec.extra_read_dirs = {s_sdk, s_bin};
        spec.ssh_stand_in_dir = s_stand;
        spec.argv = {s_tool, "--work"};
        spec.explicit_env = {"PATH=" + s_bin + ":/usr/bin:/bin", "LANG=C"};
        spec.caller_env = {"SSH_AUTH_SOCK=/tmp/agent.sock", "LD_PRELOAD=/tmp/evil.so", "TERM=xterm-256color"};
        const bool inject_ssh_pass = rng.coin(15);
        spec.pass_env = inject_ssh_pass ? std::vector<std::string>{"TERM", "SSH_AUTH_SOCK"}
                                        : std::vector<std::string>{"TERM"};

        if (spec.role == SeatRole::child) {
            spec.outer_read_dirs = {s_ai, s_tmp, s_sdk, s_bin, s_stand};
            spec.outer_write_dirs = {s_ai, s_tmp};
            if (rng.coin(25)) {
                // Fault: child tries to escalate write grant outside outer_write_dirs!
                spec.extra_write_dirs.push_back(s_sdk);
            }
        }

        const bool inject_secret = rng.coin(25);
        if (inject_secret) {
            const char* sec = kSecrets[rng.uniform(static_cast<std::uint32_t>(sizeof(kSecrets) / sizeof(kSecrets[0])))];
            if (rng.coin()) spec.argv.push_back(std::string("--token=") + sec);
            else spec.explicit_env.push_back(std::string("OAUTH_TOKEN=") + sec);
        }

        const bool inject_bad_egress = rng.coin(20);
        if (inject_bad_egress) {
            spec.net_allow.push_back(rng.coin() ? "8.8.8.8:443" : "127.0.0.1:22");
        } else if (rng.coin(30)) {
            spec.net_allow.push_back("127.0.0.1:6379");
        }

        const bool inject_bad_read_grant = rng.coin(25);
        if (inject_bad_read_grant) {
            spec.extra_read_dirs.push_back(rng.coin() ? (s_login + "/.ssh") : s_sib);
        }

        const WallPlan plan = build_plan(spec, host, vault_det);
        ++total_ops;

        if (spec.admin_unwalled || inject_secret || inject_bad_egress || inject_ssh_pass ||
            inject_bad_read_grant || (spec.role == SeatRole::child && !spec.extra_write_dirs.empty())) {
            if (plan.ok()) {
                CHECK_DETAIL(false, std::string("seed=") + std::to_string(seed) + " faulty spec unexpectedly passed");
                break;
            }
            continue;
        }

        if (!plan.ok()) {
            CHECK_DETAIL(false, std::string("seed=") + std::to_string(seed) + " unexpected refusal: " +
                                    plan.refusals.front().code + " " + plan.refusals.front().detail);
            break;
        }

        // Safety invariants on every accepted WallPlan:
        if (plan.unwalled) {
            CHECK_DETAIL(false, "non-admin WallPlan became unwalled");
            break;
        }
        for (const std::string& kv : plan.env) {
            if (kv.rfind("SSH_AUTH_SOCK=", 0) == 0 || kv.rfind("LD_PRELOAD=", 0) == 0) {
                CHECK_DETAIL(false, "SSH_AUTH_SOCK or LD_PRELOAD leaked into WallPlan::env");
                break;
            }
        }
        for (const std::string& rd : plan.read_dirs) {
            if (is_under_or_equal(rd, s_sib) || is_under_or_equal(rd, s_login + "/.ssh")) {
                CHECK_DETAIL(false, "sibling home or ~/.ssh leaked into read_dirs: " + rd);
                break;
            }
        }
        if (spec.role == SeatRole::child) {
            for (const std::string& wd : plan.write_dirs) {
                if (!any_under_list(wd, spec.outer_write_dirs)) {
                    CHECK_DETAIL(false, "child write grant escaped outer_write_dirs: " + wd);
                    break;
                }
            }
        }
        for (std::uint16_t port : plan.net_ports) {
            if (port == 22) {
                CHECK_DETAIL(false, "port 22 leaked into net_ports");
                break;
            }
        }
    }

    fs::remove_all(base, ec);
    CHECK(total_ops == seeds * 2);
    std::printf("wall_dst_test: %llu seeds (%llu ops) passed\n",
                static_cast<unsigned long long>(seeds),
                static_cast<unsigned long long>(total_ops));
    return wall_check::finish("app_wall_dst");
}
