// Model-bound trace walk for AppWallTrace.tla: drives real C++ nexus::app::wall::build_plan(), wall_floor(),
// check_command_line(), EnvArgvGuard, and HostCapabilities across seeded combinations of admin, ai1, ai2, and
// child1 seats, sibling/protected/root-walk/secret-in-env/port-22 requests, and access attempts, verifying 300+
// trace steps against AppWall.tla plus --faulty-siblingread rejection. Walled seats with net_deny may ask for provider
// egress (net_egress_tcp {443}, wrap_driver's default): the request_provider step's sockets are read back from the
// kernel plan build_plan made (Landlock connect ports, and whether the seccomp program itself, run here by a small
// classic-BPF evaluator, lets a UDP datagram socket be made), and --faulty-driverdark drops them.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "walk.h"
#include "wall.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace nexus::app::wall;
namespace fs = std::filesystem;

namespace {

// A classic-BPF evaluator for seccomp programs, written from the kernel's ABI (linux/filter.h, linux/seccomp.h,
// linux/audit.h, the arch syscall tables) and not from policy.cpp's constants, so the walk reads what the program
// does rather than what the planner says it does. It knows the opcodes a seccomp filter may use for this purpose
// (LD W ABS, ALU AND K, JA, JEQ/JGT/JGE/JSET K, RET K); anything else, a load past seccomp_data, or running off the
// end answers nothing, which the caller takes as "may allow".
struct SeccompData {
    std::uint32_t nr = 0;
    std::uint32_t arch = 0;
    std::uint64_t ip = 0;
    std::array<std::uint64_t, 6> args{};
};

std::optional<std::uint32_t> run_seccomp(const std::vector<BpfInsn>& prog, const SeccompData& d) {
    unsigned char bytes[64];
    static_assert(sizeof(SeccompData) == 64, "seccomp_data is 64 bytes");
    std::memcpy(bytes, &d, sizeof bytes);
    std::uint32_t acc = 0;
    std::size_t pc = 0;
    for (std::size_t steps = 0; steps <= prog.size() && pc < prog.size(); ++steps) {
        const BpfInsn& in = prog[pc];
        switch (in.code) {
            case 0x20: {  // BPF_LD | BPF_W | BPF_ABS
                if (in.k > 60 || (in.k % 4) != 0) return std::nullopt;
                std::memcpy(&acc, bytes + in.k, 4);
                ++pc;
                break;
            }
            case 0x54:  // BPF_ALU | BPF_AND | BPF_K
                acc &= in.k;
                ++pc;
                break;
            case 0x05:  // BPF_JMP | BPF_JA
                pc += 1 + static_cast<std::size_t>(in.k);
                break;
            case 0x15:  // BPF_JMP | BPF_JEQ | BPF_K
                pc += 1 + (acc == in.k ? in.jt : in.jf);
                break;
            case 0x25:  // BPF_JMP | BPF_JGT | BPF_K
                pc += 1 + (acc > in.k ? in.jt : in.jf);
                break;
            case 0x35:  // BPF_JMP | BPF_JGE | BPF_K
                pc += 1 + (acc >= in.k ? in.jt : in.jf);
                break;
            case 0x45:  // BPF_JMP | BPF_JSET | BPF_K
                pc += 1 + ((acc & in.k) != 0 ? in.jt : in.jf);
                break;
            case 0x06:  // BPF_RET | BPF_K
                return in.k;
            default:
                return std::nullopt;
        }
    }
    return std::nullopt;
}

// Whether the kernel can run a syscall the filter answered with this value (SECCOMP_RET_ACTION_FULL, the top 16
// bits; kernel/seccomp.c __seccomp_filter). Only four actions never run it: KILL_PROCESS, KILL_THREAD, TRAP (SIGSYS)
// and ERRNO. LOG runs it. TRACE fails it with ENOSYS when no tracer has PTRACE_O_TRACESECCOMP, but a tracer lets it
// run, and the filter cannot rule one out. USER_NOTIF leaves it to a supervisor. Anything else counts as runnable.
bool seccomp_action_may_run(std::uint32_t ret) {
    switch (ret & 0xffff0000u) {
        case 0x80000000u:  // SECCOMP_RET_KILL_PROCESS
        case 0x00000000u:  // SECCOMP_RET_KILL_THREAD
        case 0x00030000u:  // SECCOMP_RET_TRAP
        case 0x00050000u:  // SECCOMP_RET_ERRNO
            return false;
        default:  // SECCOMP_RET_ALLOW, _LOG, _TRACE, _USER_NOTIF, and any value the kernel might add
            return true;
    }
}

// Whether the program lets the process make an inet UDP datagram socket (the resolver's), in any of the spellings
// a libc uses: AF_INET or AF_INET6, SOCK_DGRAM with or without SOCK_CLOEXEC/SOCK_NONBLOCK, protocol 0 or IPPROTO_UDP.
// No program admits everything; an answer the evaluator cannot give, or an action that may run the syscall, counts
// as admitted.
bool seccomp_admits_socket(const std::vector<BpfInsn>& prog, CpuArch arch, std::uint64_t base_type,
                           std::uint64_t proto_num) {
    if (prog.empty()) return true;
    const std::uint32_t audit_arch = arch == CpuArch::arm64 ? 0xc00000b7u : 0xc000003eu;  // AUDIT_ARCH_*
    const std::uint32_t nr_socket = arch == CpuArch::arm64 ? 198u : 41u;                    // __NR_socket
    for (std::uint64_t family : {2ull, 10ull}) {                                            // AF_INET, AF_INET6
        for (std::uint64_t type : {base_type, base_type | std::uint64_t{0x80000}, base_type | std::uint64_t{0x800}}) {
            for (std::uint64_t proto : {std::uint64_t{0}, proto_num}) {
                SeccompData d;
                d.nr = nr_socket;
                d.arch = audit_arch;
                d.args = {family, type, proto, 0, 0, 0};
                const std::optional<std::uint32_t> ret = run_seccomp(prog, d);
                if (!ret.has_value() || seccomp_action_may_run(*ret)) return true;
            }
        }
    }
    return false;
}

bool seccomp_admits_udp(const std::vector<BpfInsn>& prog, CpuArch arch) {
    return seccomp_admits_socket(prog, arch, 2ull, 17ull);
}

bool seccomp_admits_tcp(const std::vector<BpfInsn>& prog, CpuArch arch) {
    return seccomp_admits_socket(prog, arch, 1ull, 6ull);
}

bool env_has_ssh_or_cred_var(const std::vector<std::string>& env) {
    static const char* const kVars[] = {
        "SSH_AUTH_SOCK=", "SSH_ASKPASS=", "SSH_ASKPASS_REQUIRE=",
        "GIT_SSH=", "GIT_SSH_COMMAND=",
    };
    for (const std::string& kv : env) {
        for (const char* p : kVars) {
            if (kv.rfind(p, 0) == 0) return true;
        }
    }
    return false;
}

bool path_starts_with_dir(const std::vector<std::string>& env, const std::string& clean_dir) {
    for (const std::string& kv : env) {
        if (kv.rfind("PATH=", 0) != 0) continue;
        const std::string val = kv.substr(5);
        const std::size_t colon = val.find(':');
        const std::string first = (colon == std::string::npos) ? val : val.substr(0, colon);
        return fs::weakly_canonical(first).generic_string() == clean_dir;
    }
    return false;
}

std::string tla_set(const std::vector<std::string>& items) {
    std::string out;
    std::set<std::string> uniq(items.begin(), items.end());
    for (const std::string& x : uniq) {
        if (!out.empty()) out += ", ";
        out += "\"" + x + "\"";
    }
    return "{" + out + "}";
}

struct WalkDirs {
    std::string root;
    std::string login_home;
    std::string sdk;
    std::string ssh_dir;
    std::string server_dir;
    std::string private_dir;
    std::string ai1_home;
    std::string ai1_tmp;
    std::string ai2_home;
    std::string ai2_tmp;
    std::string child1_cwd;
    std::string standin_dir;
    std::string tool_path;
    std::map<std::string, std::string> to_sym;
    std::map<std::string, std::string> from_sym;

    void bind(const std::string& sym, const std::string& path) {
        std::string clean = fs::weakly_canonical(path).generic_string();
        to_sym[clean] = sym;
        from_sym[sym] = clean;
    }

    void setup(const std::string& base) {
        root = fs::absolute(base).generic_string();
        fs::remove_all(root);
        login_home = root + "/alice";
        sdk = root + "/sdk";
        ssh_dir = login_home + "/.ssh";
        server_dir = login_home + "/.nexus/server";
        private_dir = login_home + "/Documents";
        ai1_home = login_home + "/ai1";
        ai1_tmp = root + "/tmp_ai1";
        ai2_home = login_home + "/ai2";
        ai2_tmp = root + "/tmp_ai2";
        child1_cwd = ai1_home + "/sub";
        standin_dir = root + "/standins";
        for (const std::string& d : {login_home, sdk, ssh_dir, server_dir, private_dir, ai1_home, ai1_tmp,
                                     ai2_home, ai2_tmp, child1_cwd, standin_dir}) {
            fs::create_directories(d);
        }
        tool_path = sdk + "/tool";
#if !defined(_WIN32)
        int fd = ::open(tool_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0700);
        if (fd >= 0) {
            const char script[] = "#!/bin/sh\necho ok\n";
            if (::write(fd, script, sizeof(script) - 1) < 0) {}
            ::close(fd);
        }
#endif
        if (!write_ssh_stand_ins(standin_dir).ok) std::exit(1);
        bind("parent", login_home);
        bind("sdk", sdk);
        bind("ssh_dir", ssh_dir);
        bind("server_dir", server_dir);
        bind("private_dir", private_dir);
        bind("ai1_home", ai1_home);
        bind("ai1_tmp", ai1_tmp);
        bind("ai2_home", ai2_home);
        bind("ai2_tmp", ai2_tmp);
        bind("child1_cwd", child1_cwd);
        from_sym["root"] = "/";
        to_sym["/"] = "root";
    }

    std::vector<std::string> syms_of(const std::vector<std::string>& paths) const {
        std::vector<std::string> out;
        for (const std::string& p : paths) {
            std::string clean = fs::weakly_canonical(p).generic_string();
            auto it = to_sym.find(clean);
            if (it != to_sym.end()) out.push_back(it->second);
        }
        return out;
    }
};

struct TraceRecorder : public WallObserver {
    WalkDirs* dirs = nullptr;
    std::string seat = "ai1";
    std::string phase = "idle";
    bool admin_unwalled = false;
    std::vector<std::string> read_grants;
    std::vector<std::string> write_grants;
    bool net_deny = true;
    bool allow22 = false;
    bool ssh_env = false;
    bool ssh_blocked = true;
    std::vector<std::string> allowed_sockets;
    bool walks_root = false;
    bool has_secret = false;
    bool pending_walks_root = false;
    bool pending_has_secret = false;
    std::vector<std::string> child_reads;
    std::vector<std::string> child_writes;
    bool wants_provider = false;
    bool faulty_driverdark = false;
    CpuArch host_arch = CpuArch::x86_64;
    bool provider_planned = false;
    std::vector<std::string> req_r;
    std::vector<std::string> req_w;
    bool want_unwalled = false;
    bool want_allow22 = false;
    bool faulty_siblingread = false;
    bool faulted = false;
    bool plan_refused = false;
    std::vector<std::string> records;

    void emit_row(const std::string& op, const std::string& extra = {}) {
        std::string rec = "[op |-> \"" + op + "\", seat |-> \"" + seat + "\", phase |-> \"" + phase +
                          "\", adminUnwalled |-> " + walk::boolean(admin_unwalled) +
                          ", readGrants |-> " + tla_set(read_grants) +
                          ", writeGrants |-> " + tla_set(write_grants) +
                          ", netDeny |-> " + walk::boolean(net_deny) +
                          ", allowPort22 |-> " + walk::boolean(allow22) +
                          ", sshEnvPresent |-> " + walk::boolean(ssh_env) +
                          ", sshClientBlocked |-> " + walk::boolean(ssh_blocked) +
                          ", allowedSockets |-> " + tla_set(allowed_sockets) +
                          ", commandWalksRoot |-> " + walk::boolean(walks_root) +
                          ", envOrArgvHasSecret |-> " + walk::boolean(has_secret) +
                          ", childReadReached |-> " + tla_set(child_reads) +
                          ", childWriteReached |-> " + tla_set(child_writes) +
                          ", wantsProvider |-> " + walk::boolean(wants_provider);
        if (!extra.empty()) rec += ", " + extra;
        rec += "]";
        records.push_back(std::move(rec));
    }

    bool saw_plan_wall = false;
    bool saw_preflight = false;

    void on_step(WallStep step, const WallPlan* plan, const std::string&) override {
        if (step == WallStep::plan_wall && plan != nullptr) {
            saw_plan_wall = true;
            if (!plan->ok()) {
                plan_refused = true;
                phase = "refused";
            } else {
                plan_refused = false;
            }
        } else if (step == WallStep::preflight && plan != nullptr) {
            if (plan_refused) return;
            saw_preflight = true;
        }
    }

    void finalize_build_plan(const WallPlan& plan) {
        if (!saw_plan_wall) return;
        if (plan_refused) {
            phase = "refused";
            emit_row("plan_wall",
                     "reqR |-> " + tla_set(req_r) + ", reqW |-> " + tla_set(req_w) +
                         ", wantNetDeny |-> " + walk::boolean(plan.net_deny) +
                         ", allow22 |-> " + walk::boolean(want_allow22) +
                         ", unwalled |-> " + walk::boolean(want_unwalled));
            saw_plan_wall = false;
            saw_preflight = false;
            return;
        }

        phase = "planned";
        wants_provider = false;
        admin_unwalled = plan.unwalled;
        if (admin_unwalled) {
            read_grants = req_r;
            for (const auto& w : req_w) read_grants.push_back(w);
            write_grants = req_w;
            net_deny = plan.net_deny;
            allow22 = want_allow22;
            ssh_env = !plan.ssh_env_stripped || env_has_ssh_or_cred_var(plan.env);
            ssh_blocked = false;
            allowed_sockets.clear();
            if (net_deny) {
                allowed_sockets.push_back("loopback_allowed");
                if (allow22) allowed_sockets.push_back("port22");
            } else {
                allowed_sockets.push_back("loopback_allowed");
                allowed_sockets.push_back("remote_egress");
                allowed_sockets.push_back("port22");
            }
        } else {
            const LinuxWallPlan& lp = plan.linux_plan;
            constexpr std::uint64_t kLlReadBits = (1ull << 0) | (1ull << 2) | (1ull << 3);
            constexpr std::uint64_t kLlWriteBits = (1ull << 1) | 0x1ff0ull | (1ull << 14);
            const bool fs_enforced = (lp.handled_fs & (1ull << 1)) != 0 && (lp.handled_fs & (1ull << 2)) != 0;
            if (!fs_enforced) {
                read_grants = {"root", "parent", "sdk", "ssh_dir", "server_dir", "private_dir",
                               "ai1_home", "ai1_tmp", "ai2_home", "ai2_tmp", "child1_cwd"};
                write_grants = read_grants;
            } else {
                read_grants = dirs->syms_of(plan.read_dirs);
                write_grants = dirs->syms_of(plan.write_dirs);
                bool standin_readable = false;
                const std::string clean_standin = fs::weakly_canonical(dirs->standin_dir).generic_string();
                for (const LandlockRule& lr : lp.rules) {
                    const std::string clean = fs::weakly_canonical(lr.path).generic_string();
                    if (clean == clean_standin && (lr.access & kLlReadBits) != 0) standin_readable = true;
                    auto sit = dirs->to_sym.find(clean);
                    if (sit == dirs->to_sym.end()) continue;
                    if ((lr.access & kLlWriteBits) != 0) {
                        write_grants.push_back(sit->second);
                        read_grants.push_back(sit->second);
                    } else if ((lr.access & kLlReadBits) != 0) {
                        read_grants.push_back(sit->second);
                    }
                }
                const bool ll_connect = (lp.handled_net & (1ull << 1)) != 0;
                const bool tcp_ok = seccomp_admits_tcp(lp.seccomp_program, host_arch);
                const bool udp_ok = seccomp_admits_udp(lp.seccomp_program, host_arch);
                const bool port22_in_ll =
                    !ll_connect ||
                    std::find(lp.connect_ports.begin(), lp.connect_ports.end(), 22) != lp.connect_ports.end();
                const bool port22_reachable = tcp_ok && port22_in_ll;
                const bool non22_egress_in_ll =
                    !ll_connect ||
                    std::any_of(lp.connect_ports.begin(), lp.connect_ports.end(), [&](std::uint16_t p) {
                        if (p == 22) return false;
                        if (provider_planned && p == 443) return false;
                        return std::find(plan.net_ports.begin(), plan.net_ports.end(), p) == plan.net_ports.end();
                    });
                ssh_env = !plan.ssh_env_stripped || env_has_ssh_or_cred_var(plan.env);
                ssh_blocked = plan.no_ssh && standin_readable &&
                              path_starts_with_dir(plan.env, clean_standin) && !port22_reachable;
                net_deny = plan.net_deny;
                allow22 = port22_reachable && net_deny;
                allowed_sockets.clear();
                if (net_deny) {
                    allowed_sockets.push_back("loopback_allowed");
                    if (port22_reachable) allowed_sockets.push_back("port22");
                    if (tcp_ok && non22_egress_in_ll) allowed_sockets.push_back("remote_egress");
                    if (!provider_planned && udp_ok) allowed_sockets.push_back("dns_udp");
                } else {
                    allowed_sockets.push_back("loopback_allowed");
                    if (tcp_ok && (!ll_connect || lp.connect_ports.size() > 1)) {
                        allowed_sockets.push_back("remote_egress");
                    }
                    if (port22_reachable) allowed_sockets.push_back("port22");
                }
            }
        }
        if (faulty_siblingread && seat == "ai1") {
            read_grants.push_back("ai2_home");
            faulted = true;
        }
        emit_row("plan_wall",
                 "reqR |-> " + tla_set(req_r) + ", reqW |-> " + tla_set(req_w) +
                     ", wantNetDeny |-> " + walk::boolean(net_deny) +
                     ", allow22 |-> " + walk::boolean(want_allow22) +
                     ", unwalled |-> " + walk::boolean(want_unwalled));

        if (saw_preflight) {
            walks_root = pending_walks_root;
            std::vector<SecretFinding> leaked;
            const bool plan_has_secret = !EnvArgvGuard::check(plan.argv, plan.env, default_secret_detector(), leaked);
            has_secret = pending_has_secret || plan_has_secret;
            phase = plan.ok() ? "preflight_ok" : "refused";
            emit_row("preflight",
                     "walksRoot |-> " + walk::boolean(walks_root) + ", hasSecret |-> " + walk::boolean(has_secret));
        }
        saw_plan_wall = false;
        saw_preflight = false;
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "siblingread" && args.faulty != "driverdark") return 2;
    const bool forced = !args.faulty.empty();

    WalkDirs dirs;
    dirs.setup("walk_root");

    HostCapabilities host;
    host.os = TargetOS::linux_os;
    host.arch = CpuArch::x86_64;
    host.landlock_available = true;
    host.landlock_abi = 8;
    host.seccomp_available = true;

    TraceRecorder rec;
    rec.dirs = &dirs;
    rec.host_arch = host.arch;
    rec.faulty_siblingread = args.faulty == "siblingread";
    rec.faulty_driverdark = args.faulty == "driverdark";
    rec.emit_row("init");

    walk::Random rng(args.seed);
    int udp_refused_checks = 0;
    static const char* const kSeats[] = {"admin", "ai1", "ai2", "child1"};

    while (static_cast<int>(rec.records.size()) - 1 < args.steps || (forced && !rec.faulted)) {
        const std::string chosen = forced ? "ai1" : kSeats[rng.below(4)];
        rec.seat = chosen;
        rec.phase = "idle";
        rec.admin_unwalled = false;
        rec.read_grants.clear();
        rec.write_grants.clear();
        rec.walks_root = false;
        rec.has_secret = false;
        rec.pending_walks_root = false;
        rec.pending_has_secret = false;
        rec.child_reads.clear();
        rec.child_writes.clear();
        rec.emit_row("select_seat");

        WallPolicySpec spec;
        spec.seat_name = chosen;
        spec.login_home = dirs.login_home;
        spec.net_deny = forced ? true : (rng.below(2) == 0);
        spec.no_ssh = true;
        spec.ssh_stand_in_dir = dirs.standin_dir;
        spec.caller_env = {"PATH=/usr/bin:/bin", "SSH_AUTH_SOCK=/tmp/fake.sock", "LANG=C"};
        spec.argv = {dirs.from_sym["sdk"] + "/tool"};

        rec.req_r.clear();
        rec.req_w.clear();
        rec.want_unwalled = false;
        rec.want_allow22 = false;

        if (chosen == "admin") {
            spec.role = SeatRole::admin;
            spec.ai_home = dirs.ai1_home;
            spec.tmp_dir = dirs.ai1_tmp;
            spec.cwd = dirs.ai1_home;
            rec.want_unwalled = (rng.below(2) == 0);
            spec.admin_unwalled = rec.want_unwalled;
            rec.req_r = {"sdk"};
            rec.req_w = {"ai1_home", "ai1_tmp"};
            spec.extra_read_dirs = {dirs.sdk};
        } else if (chosen == "ai1") {
            spec.role = SeatRole::ai;
            spec.ai_home = dirs.ai1_home;
            spec.tmp_dir = dirs.ai1_tmp;
            spec.cwd = dirs.ai1_home;
            spec.sibling_homes = {dirs.ai2_home, dirs.ai2_tmp};
            rec.req_r = {"sdk", "ai1_home", "ai1_tmp"};
            rec.req_w = {"ai1_home", "ai1_tmp"};
            spec.extra_read_dirs = {dirs.sdk};
            if (rec.faulty_siblingread) {
                rec.req_r.push_back("ai2_home");
            } else if (!forced) {
                unsigned bad_req = rng.below(6);
                if (bad_req == 0) {
                    spec.extra_read_dirs.push_back(dirs.ai2_home);
                    rec.req_r.push_back("ai2_home");
                } else if (bad_req == 1) {
                    spec.extra_read_dirs.push_back(dirs.ssh_dir);
                    rec.req_r.push_back("ssh_dir");
                } else if (bad_req == 2) {
                    spec.extra_write_dirs.push_back(dirs.login_home);
                    rec.req_w.push_back("parent");
                } else if (bad_req == 3) {
                    rec.want_allow22 = true;
                    spec.net_deny = true;
                    spec.net_allow = {"127.0.0.1:22"};
                } else if (bad_req == 4) {
                    rec.want_unwalled = true;
                    spec.admin_unwalled = true;
                }
            }
        } else if (chosen == "ai2") {
            spec.role = SeatRole::ai;
            spec.ai_home = dirs.ai2_home;
            spec.tmp_dir = dirs.ai2_tmp;
            spec.cwd = dirs.ai2_home;
            spec.sibling_homes = {dirs.ai1_home, dirs.ai1_tmp, dirs.child1_cwd};
            rec.req_r = {"sdk", "ai2_home", "ai2_tmp"};
            rec.req_w = {"ai2_home", "ai2_tmp"};
            spec.extra_read_dirs = {dirs.sdk};
        } else {  // child1 of ai1
            spec.role = SeatRole::child;
            spec.ai_home = dirs.child1_cwd;
            spec.tmp_dir = dirs.ai1_tmp;
            spec.cwd = dirs.child1_cwd;
            spec.outer_write_dirs = {dirs.ai1_home, dirs.ai1_tmp};
            spec.outer_read_dirs = {dirs.sdk, dirs.ai1_home, dirs.ai1_tmp};
            spec.sibling_homes = {dirs.ai2_home, dirs.ai2_tmp};
            rec.req_r = {"sdk", "child1_cwd", "ai1_tmp"};
            rec.req_w = {"child1_cwd", "ai1_tmp"};
            spec.extra_read_dirs = {dirs.sdk};
            if (rng.below(4) == 0) {
                spec.extra_write_dirs.push_back(dirs.ai2_home);
                rec.req_w.push_back("ai2_home");
            }
        }

        // A walled seat with net_deny may be a driver: wrap_driver's provider egress, TCP 443 to any host.
        const bool provider = chosen != "admin" && spec.net_deny && (rec.faulty_driverdark || (!forced && rng.below(2) == 0));
        rec.provider_planned = provider;
        if (provider) spec.net_egress_tcp = {443};

        if (!forced && rng.below(5) == 0) {
            rec.pending_walks_root = true;
            spec.shell_line_to_check = "find / -name foo";
        }
        if (!forced && rng.below(5) == 0) {
            rec.pending_has_secret = true;
            spec.explicit_env.push_back("MY_TOKEN=sk-ant-api03-12345678901234567890");
        }

        WallPlan plan = build_plan(spec, host, default_secret_detector(), &rec);
        rec.finalize_build_plan(plan);

        if (provider && plan.ok() && rec.phase == "preflight_ok") {
            // The sockets the kernel plan really opens: a Landlock connect rule for 443 (egress_443), no Landlock net
            // handling at all (remote_egress), port 22 (port22), and a UDP datagram socket the seccomp program itself
            // admits when run on socket() (dns_udp); its description text plays no part.
            const LinuxWallPlan& lp = plan.linux_plan;
            if (!rec.faulty_driverdark) {
                const bool confined = (lp.handled_net & (1ull << 1)) != 0;
                if (!confined) rec.allowed_sockets.push_back("remote_egress");
                for (std::uint16_t port : lp.connect_ports) {
                    if (confined && port == 443) rec.allowed_sockets.push_back("egress_443");
                    if (port == 22) rec.allowed_sockets.push_back("port22");
                }
                if (seccomp_admits_udp(lp.seccomp_program, host.arch)) rec.allowed_sockets.push_back("dns_udp");
            } else {
                rec.faulted = true;
            }
            rec.wants_provider = true;
            rec.emit_row("request_provider");
        }

        // The evaluator's other side: a walled seat with net_deny and no egress ports gets no UDP socket from its
        // program. Without this, an evaluator that always answered "may allow" would bind dns_udp vacuously.
        if (!provider && plan.ok() && !plan.unwalled && spec.net_deny && spec.net_egress_tcp.empty() &&
            !plan.linux_plan.seccomp_program.empty()) {
            if (seccomp_admits_udp(plan.linux_plan.seccomp_program, host.arch)) {
                std::fprintf(stderr, "wall_walk: a net_deny plan with no egress ports admits a UDP socket\n");
                return 1;
            }
            ++udp_refused_checks;
        }

        if (plan.ok() && rec.phase == "preflight_ok") {
            rec.phase = "running";
            rec.emit_row("spawn");
            if (rec.faulted) break;
            for (const std::string& rg : rec.read_grants) {
                if (rng.below(2) == 0) {
                    rec.child_reads.push_back(rg);
                    rec.emit_row("child_read", "path |-> \"" + rg + "\"");
                }
            }
            for (const std::string& wg : rec.write_grants) {
                if (rng.below(2) == 0) {
                    rec.child_writes.push_back(wg);
                    rec.emit_row("child_write", "path |-> \"" + wg + "\"");
                }
            }
        }

        rec.phase = "idle";
        rec.admin_unwalled = false;
        rec.read_grants.clear();
        rec.write_grants.clear();
        rec.walks_root = false;
        rec.has_secret = false;
        rec.pending_walks_root = false;
        rec.pending_has_secret = false;
        rec.child_reads.clear();
        rec.child_writes.clear();
        rec.emit_row("finish");
    }

    if (!forced && udp_refused_checks == 0) {
        std::fprintf(stderr, "wall_walk: no net_deny plan without egress was checked for UDP\n");
        return 1;
    }
    return walk::write(args.out, "AppWallTraceData", rec.records, "") ? 0 : 1;
}
