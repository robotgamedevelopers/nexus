// nexus embed, part B: the wall's plans as data (plan.h).
#include "plan.h"

#include <algorithm>
#include <cstdio>

namespace nexus::app::embed_wall::plan {

std::string bad_path(const std::string& p) {
    if (p.empty() || p[0] != '/') return "is not absolute";
    if (p == "/") return "is the root";
    for (char c : p) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f) return "holds a control byte";
        if (c == '"' || c == '\\') return "holds a quote or backslash";
    }
    std::size_t start = 0;
    while (start < p.size()) {
        std::size_t slash = p.find('/', start);
        if (slash == std::string::npos) slash = p.size();
        const std::string seg = p.substr(start, slash - start);
        if (seg == ".." || seg == ".") return "holds a '.' or '..' segment";
        start = slash + 1;
    }
    return {};
}

bool under(const std::string& path, const std::string& dir) {
    if (dir.empty()) return false;
    if (path == dir) return true;
    const std::string d = dir.back() == '/' ? dir : dir + "/";
    return path.compare(0, d.size(), d) == 0;
}

// ---------------------------------------------------------------------------------------------------------------
// macOS

DarwinPlan darwin_plan(const Paths& p, std::uint16_t proxy_port, std::uint16_t mcp_port,
                       const std::vector<std::string>& args_after_binary, bool allow_fork) {
    DarwinPlan d;
    std::string s;
    s += "(version 1)\n";
    s += "(deny default)\n";
    s += "(import \"system.sb\")\n";
    // Fork only for a harness that needs it (agy); its forked child is under this same profile and may exec only
    // BINARY. claude and codex run with fork denied (deny default covers process-fork).
    if (allow_fork) s += "(allow process-fork)\n";
    s += "(allow process-exec (literal (param \"BINARY\")))\n";
    s += "(allow signal (target same-sandbox))\n";
    s += "(allow process-info* (target same-sandbox))\n";
    s += "(allow file-read* file-map-executable (subpath (param \"INSTALL\")))\n";
    s += "(allow file-read-metadata (path-ancestors (param \"INSTALL\")) (path-ancestors (param \"SESSION\")))\n";
    s += "(allow file-read* file-write* (subpath (param \"SESSION\")))\n";
    s += "(allow file-ioctl (literal \"/dev/null\") (literal \"/dev/zero\"))\n";
    // Public CA certificates, for a harness that reads the system bundle rather than its own.
    s += "(allow file-read* (subpath \"/private/etc/ssl\"))\n";
    s += "(allow ipc-posix-shm-read-data ipc-posix-shm-read-metadata)\n";
    // No Keychain, no security agent, no single sign-on: whatever system.sb lets through, these stay shut.
    s += "(deny mach-lookup (global-name \"com.apple.SecurityServer\") (global-name-prefix \"com.apple.securityd\")\n"
         "    (global-name-prefix \"com.apple.security.\") (global-name-prefix \"com.apple.AppSSO\")\n"
         "    (global-name \"com.apple.ctkd.token-client\"))\n";
    // The only way out: TCP to this machine's loopback, on the egress proxy's port and the game MCP server's.
    char buf[96];
    if (proxy_port != 0) {
        std::snprintf(buf, sizeof(buf), "(allow network-outbound (remote tcp \"localhost:%u\"))\n",
                      static_cast<unsigned>(proxy_port));
        s += buf;
    }
    if (mcp_port != 0) {
        std::snprintf(buf, sizeof(buf), "(allow network-outbound (remote tcp \"localhost:%u\"))\n",
                      static_cast<unsigned>(mcp_port));
        s += buf;
    }
    d.profile = std::move(s);
    d.params = {"BINARY=" + p.binary, "INSTALL=" + p.install_dir, "SESSION=" + p.session_dir};
    d.argv.push_back("/usr/bin/sandbox-exec");
    for (const std::string& kv : d.params) {
        d.argv.push_back("-D");
        d.argv.push_back(kv);
    }
    d.argv.push_back("-p");
    d.argv.push_back(d.profile);
    d.argv.push_back(p.binary);
    d.argv.insert(d.argv.end(), args_after_binary.begin(), args_after_binary.end());
    return d;
}

// ---------------------------------------------------------------------------------------------------------------
// Linux

LinuxRuntime default_linux_runtime_candidates() {
    LinuxRuntime rt;
    rt.read_dirs = {"/lib", "/lib64", "/lib32", "/usr/lib", "/usr/lib64", "/usr/lib32", "/etc/ssl",
                    "/etc/ca-certificates", "/etc/pki", "/usr/share/ca-certificates", "/usr/share/zoneinfo",
                    "/sys/devices/system/cpu", "/sys/fs/cgroup"};
    rt.read_files = {"/etc/ld.so.cache", "/etc/localtime", "/etc/nsswitch.conf", "/etc/passwd", "/etc/group",
                     "/dev/urandom", "/dev/random", "/dev/zero", "/proc/cpuinfo", "/proc/meminfo", "/proc/stat",
                     "/proc/loadavg", "/proc/sys/kernel/osrelease", "/proc/sys/vm/overcommit_memory"};
    rt.rw_files = {"/dev/null", "/dev/full"};
    rt.proc_self = "/proc/self";
    return rt;
}

namespace {

// Syscall numbers per architecture.
struct Nr {
    std::uint32_t audit;
    bool x32_check;
    std::uint32_t execve, execveat, connect, socket, socketpair;
    std::uint32_t sendto, sendmsg, sendmmsg, listen, accept, accept4;
    std::vector<std::uint32_t> refused;  // EPERM always
};

Nr nr_for(bool arm64) {
    if (arm64) {
        return {0xc00000b7u, false, 221, 281, 203, 198, 199, 206, 211, 269, 201, 202, 242,
                // ptrace, io_uring x3, unshare, setns, mount, umount2, pivot_root, chroot, bpf, perf_event_open,
                // keyctl, add_key, request_key, userfaultfd, process_vm_readv, process_vm_writev, kexec_load,
                // init_module, finit_module, open_tree, move_mount, fsopen, fsmount, mount_setattr,
                // open_by_handle_at; then kcmp and the pidfd family (pidfd_send_signal, pidfd_open, pidfd_getfd,
                // process_madvise, process_mrelease), so no walled process can reach another's descriptors or memory
                {117, 425, 426, 427, 97, 268, 40, 39, 41, 51, 280, 241, 219, 217, 218, 282, 270, 271, 104, 105, 273,
                 428, 429, 430, 432, 442, 265, 272, 424, 434, 438, 440, 448}};
    }
    return {0xc000003eu, true, 59, 322, 42, 41, 53, 44, 46, 307, 50, 43, 288,
            {101, 425, 426, 427, 272, 308, 165, 166, 155, 161, 321, 298, 250, 248, 249, 323, 310, 311, 246, 175, 313,
             428, 429, 430, 432, 442, 304, 312, 424, 434, 438, 440, 448}};
}

constexpr std::uint16_t kLdWAbs = 0x20;
constexpr std::uint16_t kJeqK = 0x15;
constexpr std::uint16_t kJgeK = 0x35;
constexpr std::uint16_t kJa = 0x05;
constexpr std::uint16_t kAndK = 0x54;
constexpr std::uint16_t kRetK = 0x06;

constexpr std::uint32_t kRetKillProcess = 0x80000000u;
constexpr std::uint32_t kRetUserNotif = 0x7fc00000u;
constexpr std::uint32_t kRetAllow = 0x7fff0000u;
constexpr std::uint32_t kRetEperm = 0x00050000u | 1u;

constexpr std::uint32_t kOffNr = 0;
constexpr std::uint32_t kOffArch = 4;
constexpr std::uint32_t arg_lo(int i) { return 16u + 8u * static_cast<std::uint32_t>(i); }
constexpr std::uint32_t arg_hi(int i) { return 20u + 8u * static_cast<std::uint32_t>(i); }

constexpr std::uint32_t kAfUnix = 1;
constexpr std::uint32_t kAfInet = 2;
constexpr std::uint32_t kAfInet6 = 10;
constexpr std::uint32_t kAfNetlink = 16;
constexpr std::uint32_t kNetlinkRoute = 0;
constexpr std::uint32_t kSockStream = 1;
constexpr std::uint32_t kSockTypeMask = 0xf;
constexpr std::uint32_t kIpprotoTcp = 6;
constexpr std::uint32_t kMsgFastopen = 0x20000000u;

struct Sym {
    std::string label;
    std::uint16_t code = 0;
    std::uint32_t k = 0;
    std::string jt;
    std::string jf;
};

Status assemble(const std::vector<Sym>& src, std::vector<Insn>& out) {
    out.assign(src.size(), Insn{});
    for (std::size_t i = 0; i < src.size(); ++i) {
        auto resolve = [&](const std::string& lbl, std::uint32_t& off) -> bool {
            if (lbl.empty()) {
                off = 0;
                return true;
            }
            for (std::size_t k = i + 1; k < src.size(); ++k) {
                if (src[k].label == lbl) {
                    off = static_cast<std::uint32_t>(k - i - 1);
                    return true;
                }
            }
            return false;
        };
        Insn b;
        b.code = src[i].code;
        b.k = src[i].k;
        std::uint32_t t = 0, f = 0;
        if (!resolve(src[i].jt, t) || !resolve(src[i].jf, f)) {
            return Status::refused("plan_seccomp", "seccomp label not found ahead: " + src[i].jt + "/" + src[i].jf);
        }
        if (src[i].code == kJa) {
            b.k = t;
        } else {
            if (t > 255 || f > 255) return Status::refused("plan_seccomp", "seccomp jump too long");
            b.jt = static_cast<std::uint8_t>(t);
            b.jf = static_cast<std::uint8_t>(f);
        }
        out[i] = b;
    }
    return Status::good();
}

std::uint64_t handled_fs_for(int abi) {
    std::uint64_t fs = ll::kExecute | ll::kWriteFile | ll::kReadFile | ll::kReadDir | ll::kRemoveDir |
                       ll::kRemoveFile | ll::kMakeChar | ll::kMakeDir | ll::kMakeReg | ll::kMakeSock |
                       ll::kMakeFifo | ll::kMakeBlock | ll::kMakeSym;
    if (abi >= 2) fs |= ll::kRefer;
    if (abi >= 3) fs |= ll::kTruncate;
    if (abi >= 5) fs |= ll::kIoctlDev;
    return fs;
}

}  // namespace

Status linux_plan(const Paths& p, std::uint16_t proxy_port, std::uint16_t mcp_port, const WallHost& host,
                  const LinuxRuntime& rt, LinuxPlan& out) {
    out = LinuxPlan{};
    Status avail = wall_available(host);
    if (!avail.ok) return avail;
    if (host.os != WallHost::Os::linux_os) return Status::refused("plan_os", "the Linux plan is for Linux hosts");
    for (const std::string* path : {&p.binary, &p.install_dir, &p.session_dir}) {
        const std::string why = bad_path(*path);
        if (!why.empty()) return Status::refused("bad_path", *path + " " + why);
    }
    if (!under(p.binary, p.install_dir)) {
        return Status::refused("binary_outside_install", p.binary + " is not inside " + p.install_dir);
    }
    if (under(p.session_dir, p.install_dir) || under(p.install_dir, p.session_dir)) {
        return Status::refused("session_overlaps_install", "the session directory and the install must be apart");
    }
    const int abi = std::min(host.landlock_abi, 8);
    out.abi = abi;
    out.handled_fs = handled_fs_for(abi);
    out.handled_net = ll::kNetBindTcp | ll::kNetConnectTcp;
    if (abi >= 6) out.scoped = ll::kScopeAbstractUnix | ll::kScopeSignal;
    if (proxy_port != 0) out.connect_ports.push_back(proxy_port);
    if (mcp_port != 0 && mcp_port != proxy_port) out.connect_ports.push_back(mcp_port);

    const std::uint64_t ro = ll::kReadFile | ll::kReadDir;
    const std::uint64_t ro_file = ll::kReadFile;
    const std::uint64_t rw_file = ll::kReadFile | ll::kWriteFile | (abi >= 3 ? ll::kTruncate : 0);
    for (const std::string& d : rt.read_dirs) out.rules.push_back({d, ro, false});
    for (const std::string& f : rt.read_files) out.rules.push_back({f, ro_file, false});
    for (const std::string& f : rt.rw_files) out.rules.push_back({f, rw_file, false});
    if (!rt.interp.empty()) out.rules.push_back({rt.interp, ll::kReadFile | ll::kExecute, true});
    if (!rt.proc_self.empty()) out.rules.push_back({rt.proc_self, ro, false});
    out.rules.push_back({p.install_dir, ro | ll::kExecute, true});
    out.rules.push_back({p.session_dir, out.handled_fs & ~ll::kExecute, true});

    // seccomp
    const Nr n = nr_for(host.arm64);
    out.connect_nr = n.connect;
    std::vector<Sym> s;
    s.push_back({"", kLdWAbs, kOffArch, "", ""});
    s.push_back({"", kJeqK, n.audit, "", "kill"});
    s.push_back({"", kLdWAbs, kOffNr, "", ""});
    if (n.x32_check) s.push_back({"", kJgeK, 0x40000000u, "kill", ""});
    out.seccomp_lines.push_back("kill: a foreign architecture or x32 system call");
    s.push_back({"", kJeqK, n.execve, "exec", ""});
    s.push_back({"", kJeqK, n.execveat, "eperm", ""});
    out.seccomp_lines.push_back("execve: only the launcher's own call (its filename pointer); execveat: refused");
    s.push_back({"", kJeqK, n.connect, "notify", ""});
    out.seccomp_lines.push_back("connect: to the gate in this process, which checks the address and connects");
    s.push_back({"", kJeqK, n.socket, "socket", ""});
    s.push_back({"", kJeqK, n.socketpair, "pair", ""});
    for (std::uint32_t r : n.refused) s.push_back({"", kJeqK, r, "eperm", ""});
    out.seccomp_lines.push_back(
        "eperm: ptrace, io_uring, namespaces and mounts, bpf, perf, keys, userfaultfd, process_vm_*, modules, kcmp, "
        "pidfd_open, pidfd_getfd, pidfd_send_signal, process_madvise, process_mrelease");
    s.push_back({"", kJeqK, n.sendto, "flags3", ""});
    s.push_back({"", kJeqK, n.sendmmsg, "flags3", ""});
    s.push_back({"", kJeqK, n.sendmsg, "flags2", ""});
    s.push_back({"", kJeqK, n.listen, "eperm", ""});
    s.push_back({"", kJeqK, n.accept, "eperm", ""});
    s.push_back({"", kJeqK, n.accept4, "eperm", ""});
    out.seccomp_lines.push_back("eperm: MSG_FASTOPEN (a connect inside a send), listen, accept");
    s.push_back({"", kJa, 0, "allow", ""});

    s.push_back({"exec", kLdWAbs, arg_lo(0), "", ""});
    out.exec_lo = s.size();
    s.push_back({"", kJeqK, 0, "", "eperm"});
    s.push_back({"", kLdWAbs, arg_hi(0), "", ""});
    out.exec_hi = s.size();
    s.push_back({"", kJeqK, 0, "allow", "eperm"});

    s.push_back({"flags3", kLdWAbs, arg_lo(3), "", ""});
    s.push_back({"", kJa, 0, "fastopen", ""});
    s.push_back({"flags2", kLdWAbs, arg_lo(2), "", ""});
    s.push_back({"fastopen", kAndK, kMsgFastopen, "", ""});
    s.push_back({"", kJeqK, 0, "allow", "eperm"});

    s.push_back({"socket", kLdWAbs, arg_lo(0), "", ""});
    s.push_back({"", kJeqK, kAfNetlink, "netlink", ""});
    s.push_back({"", kJeqK, kAfInet, "inet", ""});
    s.push_back({"", kJeqK, kAfInet6, "inet", "eperm"});
    s.push_back({"inet", kLdWAbs, arg_lo(1), "", ""});
    s.push_back({"", kAndK, kSockTypeMask, "", ""});
    s.push_back({"", kJeqK, kSockStream, "", "eperm"});
    s.push_back({"", kLdWAbs, arg_lo(2), "", ""});
    s.push_back({"", kJeqK, 0, "allow", ""});
    s.push_back({"", kJeqK, kIpprotoTcp, "allow", "eperm"});
    s.push_back({"netlink", kLdWAbs, arg_lo(2), "", ""});
    s.push_back({"", kJeqK, kNetlinkRoute, "allow", "eperm"});
    out.seccomp_lines.push_back("socket: TCP over IPv4 or IPv6 and route netlink only (no unix, UDP, raw, packet)");
    s.push_back({"pair", kLdWAbs, arg_lo(0), "", ""});
    s.push_back({"", kJeqK, kAfUnix, "allow", "eperm"});
    out.seccomp_lines.push_back("socketpair: unix only");

    s.push_back({"notify", kRetK, kRetUserNotif, "", ""});
    s.push_back({"allow", kRetK, kRetAllow, "", ""});
    s.push_back({"eperm", kRetK, kRetEperm, "", ""});
    s.push_back({"kill", kRetK, kRetKillProcess, "", ""});
    return assemble(s, out.seccomp);
}

void patch_exec_pointer(LinuxPlan& plan, std::uint64_t pointer) {
    if (plan.exec_lo < plan.seccomp.size()) plan.seccomp[plan.exec_lo].k = static_cast<std::uint32_t>(pointer);
    if (plan.exec_hi < plan.seccomp.size()) plan.seccomp[plan.exec_hi].k = static_cast<std::uint32_t>(pointer >> 32);
}

// ---------------------------------------------------------------------------------------------------------------
// The connect gate

GateDecision gate_decide(const std::uint8_t* b, std::size_t len, const std::vector<std::uint16_t>& ports) {
    GateDecision d;
    if (b == nullptr || len < 2) {
        d.reason = "connect with no address";
        return d;
    }
    const unsigned family = static_cast<unsigned>(b[0]) | (static_cast<unsigned>(b[1]) << 8);
    auto port_ok = [&](std::uint16_t port) {
        return port != 0 && std::find(ports.begin(), ports.end(), port) != ports.end();
    };
    char buf[160];
    if (family == kAfInet) {
        if (len < 16) {
            d.reason = "connect with a short IPv4 address";
            return d;
        }
        const std::uint16_t port = static_cast<std::uint16_t>((b[2] << 8) | b[3]);
        std::snprintf(buf, sizeof(buf), "connect to %u.%u.%u.%u:%u", b[4], b[5], b[6], b[7], port);
        const bool loop = b[4] == 127 && b[5] == 0 && b[6] == 0 && b[7] == 1;
        if (loop && port_ok(port)) {
            d.allow = true;
            return d;
        }
        d.reason = std::string(buf) + (loop ? ": not the proxy's or the MCP server's port"
                                            : ": only 127.0.0.1 (the proxy and the MCP server) is reachable");
        return d;
    }
    if (family == kAfInet6) {
        if (len < 24) {
            d.reason = "connect with a short IPv6 address";
            return d;
        }
        const std::uint16_t port = static_cast<std::uint16_t>((b[2] << 8) | b[3]);
        const std::uint8_t* a = b + 8;
        bool zero10 = true;
        for (int i = 0; i < 10; ++i) zero10 = zero10 && a[i] == 0;
        const bool v6_loop = zero10 && a[10] == 0 && a[11] == 0 && a[12] == 0 && a[13] == 0 && a[14] == 0 &&
                             a[15] == 1;
        const bool mapped_loop = zero10 && a[10] == 0xff && a[11] == 0xff && a[12] == 127 && a[13] == 0 &&
                                 a[14] == 0 && a[15] == 1;
        std::snprintf(buf, sizeof(buf), "connect to [%s]:%u",
                      v6_loop ? "::1" : (mapped_loop ? "::ffff:127.0.0.1" : "IPv6 address"), port);
        if ((v6_loop || mapped_loop) && port_ok(port)) {
            d.allow = true;
            return d;
        }
        d.reason = std::string(buf) + ((v6_loop || mapped_loop) ? ": not the proxy's or the MCP server's port"
                                                                : ": only loopback is reachable");
        return d;
    }
    std::snprintf(buf, sizeof(buf), "connect on address family %u: only TCP to loopback is reachable", family);
    d.reason = buf;
    return d;
}

}  // namespace nexus::app::embed_wall::plan
